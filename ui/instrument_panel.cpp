#include "instrument_panel.h"

#include "instrument_destinations_dialog.h"
#include "instrument_export_dialog.h"
#include "knob.h"

#include "envelope_preview.h"
#include "instrument_envelope_curve.h"
#include "instrument_destinations_dialog.h"
#include "value_spin.h"

#include "akseq/config/instrument_standard.h"  // instrumentEffectApplication: the pane's own verdict word
#include "akseq/config/driver.h"                    // the destination modal lists every registered driver
#include "akseq/config/instrument_catalog.h"        // the session driver's own source definition
#include "akseq/export/instrument_export.h"
#include "akseq/codec/genesis/tfi.h"
#include "akseq/loc/loc.h"  // akseq::loc::tr — every user-visible word in this pane comes from the catalog
#include "akseq/play/bank_instrument_model.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QPainter>
#include <QPolygon>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtGlobal>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <utility>

namespace akseq::ui {

namespace {
// The instrument list is the body's left column. Wide enough for "000  Sine Wave Mid" and room for
// longer instrument names; at 260px the keyboard still keeps plenty of room.
constexpr int kListColumnWidth = 260;
// THE NAME / SOURCE FIELDS' FLOOR. The user: "The source and name fields are far too short." They were sized
// to their own hint (~150px) whatever the pane did; this is a width a real instrument name fits in, and
// `ExpandingFieldsGrow` lets them take more when the pane has it.
constexpr int kFieldMinWidth = 320;

// YM2612 FM operator field ranges, in the order of the YM2612 register
// fields shown by the Instruments tab's FM editor.  Index 0..10 is:
// MUL, DT, TL, RS, AR, AM, DR, SR, SL, RR, SSG-EG.
constexpr int kFmOperatorMin[11] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
constexpr int kFmOperatorMax[11] = {15, 7, 127, 3, 31, 1, 31, 31, 15, 15, 15};
constexpr int kFmGlobalMin[6] = {0, 0, 0, 0, 0, 0};
constexpr int kFmGlobalMax[6] = {7, 7, 1, 7, 3, 7};

// THE SAME CORNER TEST the envelope pane applies to its knobs, applied here to a control that is SUPPOSED to
// be a box: how many of the widget's four bounding-box corners differ from the colour at its own centre. The
// pair is the point — a measurement that cannot tell a box from no box is not evidence.
int cornerEmptyCount(QWidget* widget) {
  if (widget == nullptr || widget->width() < 8 || widget->height() < 8) return -1;
  const QImage img = widget->grab().toImage();
  if (img.isNull() || img.width() < 4 || img.height() < 4) return -1;
  const QRgb middle = img.pixel(img.width() / 2, img.height() / 2);
  int empty = 0;
  if (img.pixel(0, 0) != middle) ++empty;
  if (img.pixel(img.width() - 1, 0) != middle) ++empty;
  if (img.pixel(0, img.height() - 1) != middle) ++empty;
  if (img.pixel(img.width() - 1, img.height() - 1) != middle) ++empty;
  return empty;
}

int clampTo(int value, int minimum, int maximum) {
  return value < minimum ? minimum : (value > maximum ? maximum : value);
}

// ---- THE KEY MAP'S HORIZONTAL STRIPS --------------------------------------------------------------
//
// Each row of the map is a horizontal CHANNEL STRIP, not a table row: the sample chooser first, then the
// key fields, then VOLUME / PAN / the four ADSR fields as knobs, then the REVERB switch. The widths are
// constants because the header row above the strips is built from the SAME constants — a header that
// measured itself would drift from the controls the moment a font changed.
constexpr int kStripSampleWidth = 120;
constexpr int kStripKeyWidth = 54;
constexpr int kStripKnobWidth = 58;
constexpr int kStripSwitchWidth = 70;
constexpr int kStripSpacing = 6;
constexpr int kStripRowHeight = 56;
constexpr int kStripHeaderHeight = 26;
constexpr int kStripKnobDiameter = 42;
// THE STRIPS COLUMN'S WIDTH, FROM THE SAME CONSTANTS THE STRIPS AND THEIR HEADER USE: the user's ask "the
// sample strips look too wide, we can probably cut that pane's length to stop right after the reverb" is
// answered by SIZING the column to its content instead of letting it take the row's slack; the envelope
// preview then gets the slack and grows (the next request in the same message).
constexpr int kStripsColumnWidth = 6 + kStripSampleWidth + 2 * kStripKeyWidth + 6 * kStripKnobWidth +
                                   kStripSwitchWidth + 9 * kStripSpacing + 6;
constexpr int kPreviewColumnWidth = 206;
constexpr int kPreviewMinHeight = 132;
constexpr int kPreviewMaxHeight = 300;

// ONE STRIP'S BACKGROUND AND ITS SELECTION. A plain QWidget paints nothing, so the strip's own border and
// selection fill are drawn here; the child controls sit inside its margins. Selection is the same state the
// envelope preview follows, and a click anywhere on the strip's background selects it (the child controls
// select it too, through their own change handlers).
class ChannelStrip : public QWidget {
 public:
  ChannelStrip(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
    setCursor(Qt::PointingHandCursor);
  }
  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }
  void setSelected(bool on) {
    if (selected_ == on) return;
    selected_ = on;
    update();
  }
  [[nodiscard]] bool isSelected() const noexcept { return selected_; }
  std::function<void()> onSelected;

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && onSelected) onSelected();
    QWidget::mousePressEvent(event);
  }
  void paintEvent(QPaintEvent* event) override {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(selected_ ? theme_.accent : theme_.border, 1));
    p.setBrush(selected_ ? theme_.controlBgHover : theme_.panelAltBg);
    p.drawRoundedRect(box, 5, 5);
  }

 private:
  Theme theme_ = Theme::dark();
  bool selected_ = false;
};

// 0/3/5/7 ARE THE ONLY SUSTAIN-MODE VALUES THE DRIVER HAS (docs/79 section 79.3: two ADSR2 bits, four
// combinations). A knob counts positions 0..3 and DISPLAYS the driver's own numbers, so the strip reads as
// the format's values rather than as an index into a private list.
int sustainModeFromIndex(int index) {
  static constexpr std::array<int, 4> kModes = {0, 3, 5, 7};
  return kModes[static_cast<std::size_t>(clampTo(index, 0, 3))];
}

int sustainModeIndex(int mode) {
  if (mode <= 0) return 0;
  if (mode <= 3) return 1;
  if (mode <= 5) return 2;
  return 3;
}

// The key a new drum record is seeded with: FF7's kit is twelve records at keys 24..35, so the first
// record starts at 24 and later ones follow the last; a used key is skipped rather than duplicated,
// because the driver reads an exact key first (config::drumRecordForKey).
int nextDrumKey(const std::vector<akseq::config::InstrumentDrumRecord>& records) {
  std::array<bool, 128> used{};
  for (const akseq::config::InstrumentDrumRecord& record : records) {
    if (record.key >= 0 && record.key < 128) used[static_cast<std::size_t>(record.key)] = true;
  }
  int candidate = records.empty() ? 24 : clampTo(records.back().key + 1, 24, 127);
  while (candidate < 127 && used[static_cast<std::size_t>(candidate)]) ++candidate;
  if (!used[static_cast<std::size_t>(candidate)]) return candidate;
  for (int key = 24; key < 128; ++key) {
    if (!used[static_cast<std::size_t>(key)]) return key;
  }
  return 127;
}

// A KNOB IN A STRIP: the shared `Knob` (the same control the envelope pane and the arrangement's pan pot
// use) wrapped in a fixed-width cell so the strips and their header row line up. The knob itself is a
// fixed 34px round control, so the wrapper's job is the SLOT, not the drawing.
QWidget* knobCell(Knob* knob) {
  auto* cell = new QWidget(knob->parentWidget());
  cell->setObjectName(QStringLiteral("stripKnobCell"));
  cell->setAttribute(Qt::WA_StyledBackground, false);
  cell->setFixedWidth(kStripKnobWidth);
  auto* row = new QVBoxLayout(cell);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(0);
  row->addWidget(knob, 0, Qt::AlignHCenter | Qt::AlignVCenter);
  return cell;
}

// A TEXT FIELD IN A STRIP (a key or a relative-unity key). `ValueSpin` paints the stacked up/down arrows in
// the strip's own colours — the stylesheet route for a QSpinBox's sub-controls did not satisfy the user
// ("The up and down buttons don't look right either"), so the widget is a line edit with the two buttons
// drawn by the widget itself (see ui/value_spin.h for why).
ValueSpin* keyField(const Theme& theme, QWidget* parent, int value) {
  auto* box = new ValueSpin(theme, parent);
  box->configure(0, 127, clampTo(value, 0, 127), /*emptyValue*/ -1);
  box->setFixedWidth(kStripKeyWidth);
  return box;
}

ValueSpin* tuningField(const Theme& theme, QWidget* parent, int minimum, int maximum, int value) {
  auto* box = new ValueSpin(theme, parent);
  box->configure(minimum, maximum, clampTo(value, minimum, maximum),
                 /*emptyValue*/ std::numeric_limits<int>::min());
  box->setFixedWidth(kStripKeyWidth);
  return box;
}

QString formatSignedNumber(int value) {
  return value > 0 ? QStringLiteral("+%1").arg(value) : QString::number(value);
}

}  // namespace

InstrumentPanel::InstrumentPanel(const Theme& theme, QWidget* parent) : QWidget(parent) {
  theme_ = theme;

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(0);

  heading_ = new QLabel(this);
  heading_->setObjectName(QStringLiteral("panelHeader"));
  heading_->setContentsMargins(metrics::kPad, metrics::kPadSmall, metrics::kPad, metrics::kPadSmall);
  column->addWidget(heading_);

  // "NO SONG LOADED", the same sentence the Song tab uses.
  //
  // The user's report: "Instrument tab: If no song is loaded, it should also say that." Without it the pane
  // showed an empty list and blank fields — which reads as a broken pane rather than as an absent song, and
  // those need different responses from the user. The rail hides this tab entirely without a song, so this is
  // the state a caller reaches deliberately (or a future rail policy) must land on rather than four empty
  // columns.
  //
  // CENTRED, because it is the only thing in the pane: a message pinned to the left of an otherwise empty
  // panel reads as a label that failed to load.
  nothing_ = new QLabel(QString::fromStdString(akseq::loc::tr("song.nothing")), this);
  nothing_->setObjectName(QStringLiteral("paneEmpty"));
  nothing_->setAlignment(Qt::AlignCenter);
  column->addWidget(nothing_, 1);

  // THE BODY: the list column on the LEFT, the detail stack on the RIGHT. Before this the list was a full
  // width band at the top of the pane and everything else was stacked under it, so the pane read as a list
  // with an appendix rather than as one instrument at a time.
  auto* body = new QWidget(this);
  auto* bodyRow = new QHBoxLayout(body);
  bodyRow->setContentsMargins(0, 0, 0, 0);
  bodyRow->setSpacing(0);

  listColumn_ = new QWidget(body);
  auto* listColumn = new QVBoxLayout(listColumn_);
  listColumn->setContentsMargins(0, 0, 0, 0);
  listColumn->setSpacing(0);
  list_ = new QListWidget(listColumn_);
  list_->setUniformItemSizes(true);
  list_->setFrameShape(QFrame::NoFrame);
  list_->setMinimumHeight(90);
  listColumn->addWidget(list_, 1);

  // THE WHOLE-BANK EXPORT VERB lives at the foot of the instrument list, below the last row.  The
  // per-instrument verb is the header's Export button; both open the same modal with a different scope.
  auto* bankFooter = new QWidget(listColumn_);
  bankFooter->setObjectName(QStringLiteral("instrumentBankExportFooter"));
  auto* bankFooterLayout = new QHBoxLayout(bankFooter);
  bankFooterLayout->setContentsMargins(8, 8, 8, 8);
  bankFooterLayout->setSpacing(0);
  fullBankExportButton_ = new QToolButton(bankFooter);
  fullBankExportButton_->setObjectName(QStringLiteral("instrumentBankExportButton"));
  fullBankExportButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.export.bank")));
  fullBankExportButton_->setToolTip(
      QString::fromStdString(akseq::loc::tr("instrument.export.bank.hint")));
  fullBankExportButton_->setCursor(Qt::PointingHandCursor);
  fullBankExportButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  bankFooterLayout->addWidget(fullBankExportButton_);
  listColumn->addWidget(bankFooter);
  connect(fullBankExportButton_, &QToolButton::clicked, this,
          [this]() { openInstrumentExportDialog(false); });
  listColumn_->setFixedWidth(kListColumnWidth);
  bodyRow->addWidget(listColumn_);

  // THE DETAILS SCROLL. Every control below has a legitimate minimum height — the envelope's fields, the
  // 88-key keyboard, the sample view — and their SUM exceeds a small window. Without a scroll area Qt
  // squeezes the rows into each other and the envelope's labels land on top of their values: a worse
  // defect than the dead space this replaced, and one this structure makes impossible rather than
  // unlikely. A scroll area is what a DAW does with an inspector that does not fit.
  auto* detailScroll = new QScrollArea(body);
  detailScroll->setWidgetResizable(true);
  detailScroll->setFrameShape(QFrame::NoFrame);
  // HORIZONTAL OVERFLOW IS A FALLBACK, NOT A CRIME: the pane's minimum width (list column + the strips and
  // their envelope preview) can exceed a small window, and squeezing the strips clipped controls at the
  // right edge (a screenshot, 2026-10-18). The bars appear only when they are needed.
  detailScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  bodyRow->addWidget(detailScroll, 1);
  column->addWidget(body, 1);
  body_ = body;

  auto* details = new QWidget(detailScroll);
  auto* detailColumn = new QVBoxLayout(details);
  detailColumn->setContentsMargins(0, 0, 0, 0);
  detailColumn->setSpacing(0);

  // ---- 1. THE FIELD BLOCK: name / source / GM on the LEFT, the TYPE switch on the RIGHT (docs/19 item 1)
  auto* fieldRow = new QWidget(details);
  auto* fieldRowLayout = new QHBoxLayout(fieldRow);
  fieldRowLayout->setContentsMargins(metrics::kPad, metrics::kPadSmall, metrics::kPad, metrics::kPad);
  fieldRowLayout->setSpacing(metrics::kPad);

  form_ = new QWidget(fieldRow);
  // THE FIELD BLOCK IS A TWO-LINE HEADER, at the user's request: "For GM let's put the full label MIDI
  // PRG# and put it on the same line as 'Name', and for GM NOTE we can put just 'NOTE' and put it on the
  // same line as 'Source' just to clean things up a bit up top.. and maybe make it look like a header."
  // Row 1 is NAME + MIDI PRG#, row 2 is SOURCE + NOTE; the TYPE switch stays to their right.
  auto* headerLayout = new QVBoxLayout(form_);
  headerLayout->setContentsMargins(0, 0, 0, 0);
  headerLayout->setSpacing(metrics::kPadSmall);
  auto* headerRow1 = new QHBoxLayout();
  headerRow1->setContentsMargins(0, 0, 0, 0);
  headerRow1->setSpacing(metrics::kPadSmall);
  auto* headerRow2 = new QHBoxLayout();
  headerRow2->setContentsMargins(0, 0, 0, 0);
  headerRow2->setSpacing(metrics::kPadSmall);

  name_ = new QLineEdit(form_);
  source_ = new QLineEdit(form_);
  name_->setMinimumWidth(kFieldMinWidth);
  source_->setMinimumWidth(kFieldMinWidth);
  gmPatch_ = new ValueSpin(theme_, form_);
  // -1 is "not assigned", which is a real state and must be representable: an unsigned field would
  // silently turn it into 0, and 0 is a real GM patch (Acoustic Grand Piano). `ValueSpin` shows the
  // catalog's em dash for it and paints the same stacked arrows as the strips' key fields.
  gmPatch_->configure(-1, 127, -1, /*emptyValue*/ -1);
  gmPatch_->setFixedWidth(96);

  // THE KIT PIECE FIELD. A drum's number is a GM PERCUSSION NOTE (35..81) while a melodic
  // instrument's is a PROGRAM (0..127), and the same integer means different things in the two
  // spaces -- 46 is Orchestral Harp and also Open Hi-Hat. So the note gets its own control rather
  // than being typed into the patch field, which is where the user's FF5 notes had to live when
  // there was nowhere else for them. 0 renders as "—" for the same reason -1 does on the patch:
  // "no particular piece" is a real state and must not read as note zero, which does not exist
  // (GM's percussive notes start at 35).
  gmDrumNote_ = new ValueSpin(theme_, form_);
  gmDrumNote_->configure(akseq::config::kDrumNoteAny, akseq::config::kDrumNoteMax,
                         akseq::config::kDrumNoteAny, /*emptyValue*/ akseq::config::kDrumNoteAny);
  gmDrumNote_->setFixedWidth(96);
  gmDrumNote_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.gmdrumnote.set")));

  // The three field labels, each an EXISTING catalog key — the Win32 shell labelled the same three fields
  // with the same keys (app/main.cpp:4921), so the panel and the shell cannot describe them differently.
  // `instrument.gmpatch` is the catalog's word for the GM number ("GM"), not a second label.
  //
  // THEY ARE CREATED AS WIDGETS, not passed as strings to `addRow`: a QFormLayout makes its own QLabel from a
  // string, and that label is unreachable afterwards — so a language change could never re-word it. Holding the
  // pointers is what makes `retranslate()` possible.
  nameLabel_ = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.name")), form_);
  nameLabel_->setObjectName(QStringLiteral("formLabel"));
  nameLabel_->setMinimumWidth(56);
  sourceLabel_ = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.source")), form_);
  sourceLabel_->setObjectName(QStringLiteral("formLabel"));
  sourceLabel_->setMinimumWidth(56);
  gmLabel_ = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.gmpatch")), form_);
  gmLabel_->setObjectName(QStringLiteral("formLabel"));
  gmLabel_->setMinimumWidth(92);
  gmLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  gmDrumNoteLabel_ = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.gmdrumnote")), form_);
  gmDrumNoteLabel_->setObjectName(QStringLiteral("formLabel"));
  gmDrumNoteLabel_->setMinimumWidth(92);
  gmDrumNoteLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  headerRow1->addWidget(nameLabel_);
  headerRow1->addWidget(name_, 1);
  headerRow1->addSpacing(metrics::kPad);
  headerRow1->addWidget(gmLabel_);
  headerRow1->addWidget(gmPatch_);
  headerLayout->addLayout(headerRow1);
  headerRow2->addWidget(sourceLabel_);
  headerRow2->addWidget(source_, 1);
  headerRow2->addSpacing(metrics::kPad);
  headerRow2->addWidget(gmDrumNoteLabel_);
  headerRow2->addWidget(gmDrumNote_);
  headerLayout->addLayout(headerRow2);
  // THE GAIN READOUT ROW (docs/193). One sentence about the SELECTED instrument's GAIN rate, in the field
  // block because it describes the same instrument the NAME/SOURCE rows do. It is a readout, not a control:
  // FF4's GAIN rate is calibration data for the game's bank, not a song setting (docs/27's loader gap).
  gainReadoutLabel_ = new QLabel(form_);
  gainReadoutLabel_->setObjectName(QStringLiteral("formLabel"));
  gainReadoutLabel_->setFont(theme_.uiFont(-3));
  gainReadoutLabel_->setToolTip(
      QString::fromStdString(akseq::loc::tr("instrument.gain.tooltip")));
  gainReadoutLabel_->setVisible(false);
  headerLayout->addWidget(gainReadoutLabel_);
  // THE INSTRUMENT'S OWN VIBRATO OSCILLATOR (docs/246 §246.2): GoldenEye / Banjo-Kazooie / Banjo-Tooie / DK64
  // put a pitch LFO on the INSTRUMENT record (ALInstrument vibType 0x80, vibRate, vibDepth, vibDelay) where
  // the Zelda64 / SM64 families put it on the track. The bank builder carries the source's three numbers on
  // the articulation; this strip reads them for the selected instrument and edits through the shell's reload
  // path (the tuning knobs' path). Hidden for every instrument that has none.
  vibratoBlock_ = new QWidget(form_);
  auto* vibratoLayout = new QHBoxLayout(vibratoBlock_);
  vibratoLayout->setContentsMargins(0, 0, 0, 0);
  vibratoLayout->setSpacing(metrics::kPadSmall);
  vibratoHeading_ = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.vibrato")), vibratoBlock_);
  vibratoHeading_->setObjectName(QStringLiteral("formLabel"));
  vibratoLayout->addWidget(vibratoHeading_);
  const auto addVibratoField = [&](QLabel*& label, QDoubleSpinBox*& box, const char* labelKey, double minimum,
                                   double maximum, int decimals) {
    label = new QLabel(QString::fromStdString(akseq::loc::tr(labelKey)), vibratoBlock_);
    label->setObjectName(QStringLiteral("formLabel"));
    box = new QDoubleSpinBox(vibratoBlock_);
    box->setDecimals(decimals);
    box->setRange(minimum, maximum);
    box->setSingleStep(decimals >= 3 ? 0.01 : 0.1);
    box->setKeyboardTracking(false);
    box->setFixedWidth(100);
    box->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.vibrato.tooltip")));
    vibratoLayout->addWidget(label);
    vibratoLayout->addWidget(box);
    connect(box, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) {
      if (loading_ || !loaded_ || tab_ != 0) return;
      if (vibratoRate_ == nullptr || vibratoDepth_ == nullptr || vibratoDelay_ == nullptr) return;
      if (instrumentRow_ < 0 || instrumentRow_ >= static_cast<int>(model_.instruments.size())) return;
      const auto& inst = model_.instruments[static_cast<std::size_t>(instrumentRow_)];
      // `sampleId` (the articulation the strip is showing) travels WITH `program`: the grouped N64 model's
      // instrument.program is the LAYOUT row, not a bank program, so articulationForProgram(program) would
      // edit a different row (the tuning knobs' handler had the same lesson).
      emit instrumentVibratoEdited(inst.program, inst.samples.empty() ? -1 : inst.samples.front(),
                                   vibratoRate_->value(), vibratoDepth_->value(), vibratoDelay_->value());
    });
  };
  addVibratoField(vibratoRateLabel_, vibratoRate_, "instrument.vibrato.rate", 0.0, 60.0, 2);
  addVibratoField(vibratoDepthLabel_, vibratoDepth_, "instrument.vibrato.depth", 0.0, 2400.0, 2);
  addVibratoField(vibratoDelayLabel_, vibratoDelay_, "instrument.vibrato.delay", 0.0, 4.0, 3);
  vibratoRate_->setObjectName(QStringLiteral("instrumentVibratoRate"));
  vibratoDepth_->setObjectName(QStringLiteral("instrumentVibratoDepth"));
  vibratoDelay_->setObjectName(QStringLiteral("instrumentVibratoDelay"));
  vibratoBlock_->setVisible(false);
  headerLayout->addWidget(vibratoBlock_);
  // The block takes the slack (stretch 1); the switch stays its own width at the far right.
  fieldRowLayout->addWidget(form_, 1, Qt::AlignTop);

  // The slack between the two halves belongs BETWEEN them: the block reads as fields on the left and one
  // switch on the right, which is what "put Kind and its switch on the right side" asks for.
  fieldRowLayout->addStretch(1);

  // INSTRUMENT-LEVEL TUNING KNOBS: shown when an instrument has no per-region key map (e.g. FF4-FF7)
  // and the driver supports per-instrument sample tuning.
  tuningBlock_ = new QWidget(fieldRow);
  tuningBlock_->setObjectName(QStringLiteral("stripHeader"));
  tuningBlock_->setAttribute(Qt::WA_StyledBackground, false);
  auto* tuningRow = new QHBoxLayout(tuningBlock_);
  tuningRow->setContentsMargins(0, 0, metrics::kPadSmall, 0);
  tuningRow->setSpacing(metrics::kPadSmall);
  const auto addHeaderKnob = [&](QLabel*& label, Knob*& knob, const char* labelKey,
                                 const char* tipKey, int minVal, int maxVal, bool isCoarse) {
    auto* col = new QVBoxLayout();
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(2);
    label = new QLabel(QString::fromStdString(akseq::loc::tr(labelKey)), tuningBlock_);
    label->setObjectName(QStringLiteral("formLabel"));
    label->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
    knob = new Knob(theme_, maxVal, [this, isCoarse](int changed) {
      if (loading_ || !loaded_ || tab_ != 0) return;
      if (instrumentRow_ < 0 || instrumentRow_ >= static_cast<int>(model_.instruments.size())) return;
      auto& inst = model_.instruments[static_cast<std::size_t>(instrumentRow_)];
      if (isCoarse) inst.coarseTune = clampTo(changed, -60, 60);
      else inst.fineTune = clampTo(changed, -99, 99);
      dirty_ = true;
      const int sampleId = inst.samples.empty() ? -1 : inst.samples.front();
      emit instrumentTuningEdited(inst.program, sampleId, inst.coarseTune, inst.fineTune);
      updateSummary();
      emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.status.mapchanged")));
    }, tuningBlock_, 38);
    knob->setRange(minVal, maxVal);
    knob->setValue(0);
    knob->setValueFormatter([](int v) { return formatSignedNumber(v); });
    knob->setToolTip(QString::fromStdString(akseq::loc::tr(tipKey)));
    col->addWidget(label, 0, Qt::AlignHCenter);
    col->addWidget(knob, 0, Qt::AlignHCenter);
    tuningRow->addLayout(col);
  };
  addHeaderKnob(coarseKnobLabel_, coarseKnob_, "instrument.map.column.coarse",
                "instrument.map.tip.coarse", -60, 60, true);
  addHeaderKnob(fineKnobLabel_, fineKnob_, "instrument.map.column.fine",
                "instrument.map.tip.fine", -99, 99, false);
  tuningBlock_->setVisible(false);
  fieldRowLayout->addWidget(tuningBlock_, 0, Qt::AlignTop);

  typeBlock_ = new QWidget(fieldRow);
  auto* typeColumn = new QVBoxLayout(typeBlock_);
  typeColumn->setContentsMargins(0, 0, 0, 0);
  typeColumn->setSpacing(2);
  // THE LABEL IS "TYPE", not "Kind" — docs/19 item 1, the user: "type makes more sense". It comes from
  // `instrument.kind`, whose value in both catalogs is already TYPE, so the label and the switch are one
  // catalog key apart and a translator still owns the word.
  typeLabel_ = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.kind")), typeBlock_);
  typeLabel_->setObjectName(QStringLiteral("formLabel"));
  typeLabel_->setFont(theme_.uiFont(-1));
  typeColumn->addWidget(typeLabel_);

  auto* switchRow = new QHBoxLayout();
  switchRow->setContentsMargins(0, 0, 0, 0);
  switchRow->setSpacing(0);
  // A TWO-STATE SWITCH, not a checkbox: the two states have names (MELODIC / DRUM), and the user has to be
  // able to read which one the instrument is labelled as. THE GROUP MAKES IT EXCLUSIVE: an instrument is
  // either melodic or a drum kit, never both and never neither (the user asked "should it be switches for
  // Melodic/Drum independently or should it just switch between melodic and drum? I'm not sure exactly how
  // that works" — it is ONE switch between the two labels, and the exclusive group is what makes that
  // structurally true: clicking the checked half cannot turn it off, and the model has one `kind`).
  auto* kindGroup = new QButtonGroup(this);
  kindGroup->setExclusive(true);
  kindMelodic_ = new QToolButton(typeBlock_);
  kindMelodic_->setText(QString::fromStdString(akseq::loc::tr("instrument.kind.melodic")));
  kindMelodic_->setCheckable(true);
  kindMelodic_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.kind.set.melodic")));
  kindDrum_ = new QToolButton(typeBlock_);
  kindDrum_->setText(QString::fromStdString(akseq::loc::tr("instrument.kind.drum")));
  kindDrum_->setCheckable(true);
  kindDrum_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.kind.set.drum")));
  kindGroup->addButton(kindMelodic_);
  kindGroup->addButton(kindDrum_);
  switchRow->addWidget(kindMelodic_);
  switchRow->addWidget(kindDrum_);
  typeColumn->addLayout(switchRow);

  // THE INDIVIDUAL EXPORT VERB.  It sits with TYPE because it exports what that switch describes: this
  // instrument, with its own envelope and oscillator settings, through the shared export modal.
  exportButton_ = new QToolButton(typeBlock_);
  exportButton_->setObjectName(QStringLiteral("instrumentExportButton"));
  exportButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.export")));
  exportButton_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.export.hint")));
  exportButton_->setCursor(Qt::PointingHandCursor);
  typeColumn->addWidget(exportButton_);
  connect(exportButton_, &QToolButton::clicked, this, [this]() { openInstrumentExportDialog(true); });
  fieldRowLayout->addWidget(typeBlock_, 0, Qt::AlignTop);

  detailColumn->addWidget(fieldRow);
  // THE HEADER'S LINE: a 1px rule under the field block, so it reads as the pane's header rather than as
  // two rows of controls floating above the keyboard (the user's "maybe make it look like a header").
  auto* fieldDivider = new QWidget(details);
  fieldDivider->setObjectName(QStringLiteral("fieldDivider"));
  fieldDivider->setFixedHeight(1);
  detailColumn->addWidget(fieldDivider);

  // The switch commits through the SAME path the text fields use, so a click and an Enter cannot leave the
  // model and the widgets describing different states — the failure this project has hit before, of one
  // control having two implementations.
  connect(kindMelodic_, &QToolButton::clicked, this, [this] { commitFields(); });
  connect(kindDrum_, &QToolButton::clicked, this, [this] { commitFields(); });

  // ---- 2. THE KEYBOARD, ABOVE THE KEY MAP ---------------------------------------------------------
  //
  // The user's rework: "The keyboard should be on top above the Keymap. The sample numbers on the keyboard
  // should be aligned to the bottom of the key if possible. We should also somehow separate the samples by
  // colour ... it would be a good idea to utilize the same sample colours." The key bed therefore draws the
  // sample number each key plays, bottom-aligned, in the sequencer's own per-instrument colour (the same 16
  // colours the piano roll paints notes with), and the colour provider is one lambda so a theme change and a
  // selection change cannot leave two colour sources on screen.
  keyboard_ = new KeyboardPane(theme_, details);
  // FIXED VERTICALLY: left Preferred it absorbed the detail column's spare height and painted the key bed
  // at the top of a tall empty box (screenshot, 2026-10-18: a large gap between the keyboard and the key
  // map on an FF7 instrument with no map). The stretch at the end of the detail column takes the slack.
  keyboard_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  keyboard_->setSampleColourProvider([this](int sampleId) { return sampleColourForId(sampleId); });
  connect(keyboard_, &KeyboardPane::keyPressed, this, [this](int key, int velocity) {
    emit statusMessage(QString::fromStdString(
        akseq::loc::tr("keyboard.pressed",
                       {{"key", std::to_string(key)}, {"velocity", std::to_string(velocity)}})));
    int sampleId = -1;
    if (tab_ == 1) {
      if (sampleView_ != nullptr && sampleView_->selectedSample() >= 0) {
        sampleId = sampleView_->selectedSample();
      } else {
        sampleId = currentSampleId_ >= 0 ? currentSampleId_ : panelSample_;
      }
    } else {
      sampleId = (keyboard_->sampleForKey(key) >= 0) ? keyboard_->sampleForKey(key) : panelSample_;
    }
    if (sampleId >= 0) {
      // THE AUDITION'S ENVELOPE IS THE ARTICULATION'S OWN, which is what the old envelope pane showed:
      // the region/record envelope only applies while a strip is selected, and an audition is a raw press.
      emit auditionRequested(sampleId, key, velocity, sampleAdsrFields(sampleId));
    }
  });
  connect(keyboard_, &KeyboardPane::keyReleased, this, [this](int key) {
    Q_UNUSED(key);
    emit auditionStopped();
  });
  detailColumn->addWidget(keyboard_);

  // ---- 3. THE KEY MAP: HORIZONTAL CHANNEL STRIPS + THE ENVELOPE PREVIEW ---------------------------
  //
  // The user's rework: "horizontal channel strips. Volume, Pan, ADSR settings should all be knobs ...
  // Reverb should be an on off switch ... Sample column should be first ... Let's also add an envelope
  // preview on the right side of the table so the user can see when a row is highlighted, what that ADSR
  // envelope will look like."
  //
  // FF8/FF9 instruments carry regions or drum records (docs/79 sections 79.2-79.4); an FF4-FF7 instrument
  // usually carries neither, and the section then shows a hint sentence instead of an empty strip list — an
  // empty list reads as broken, while the hint says the assigned samples cover the whole keyboard.
  keyMapSection_ = new QWidget(details);
  auto* keyMapColumn = new QVBoxLayout(keyMapSection_);
  keyMapColumn->setContentsMargins(metrics::kPad, metrics::kPadSmall, metrics::kPad, metrics::kPad);
  keyMapColumn->setSpacing(metrics::kPadSmall);

  auto* mapHeaderRow = new QHBoxLayout();
  mapHeaderRow->setContentsMargins(0, 0, 0, 0);
  mapHeaderRow->setSpacing(metrics::kPadSmall);
  keyMapHeading_ = new QLabel(keyMapSection_);
  keyMapHeading_->setObjectName(QStringLiteral("panelHeader"));
  keyMapKind_ = new QLabel(keyMapSection_);
  keyMapKind_->setObjectName(QStringLiteral("formLabel"));
  mapAdd_ = new QToolButton(keyMapSection_);
  mapRemove_ = new QToolButton(keyMapSection_);
  mapAdd_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  mapRemove_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  mapHeaderRow->addWidget(keyMapHeading_, 0, Qt::AlignVCenter);
  mapHeaderRow->addWidget(keyMapKind_, 0, Qt::AlignVCenter);
  mapHeaderRow->addStretch(1);
  // THE EFFECT DESTINATIONS MOVED OUT OF THE PANE BODY. The user: "The Effect Destinations looks like an
  // informational panel. While it's important information, we should likely move it to a modal because
  // it's making the instrument pane messy." This button opens the modal, which owns the OUTPUT/TARGET
  // driver lines, the eight-row table and the APPLICATION sentence. It sits with the key map's own controls
  // because it describes the same instrument-standard data the map edits.
  destinationsButton_ = new QToolButton(keyMapSection_);
  destinationsButton_->setObjectName(QStringLiteral("destinationsButton"));
  destinationsButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  mapHeaderRow->addWidget(destinationsButton_, 0, Qt::AlignVCenter);
  mapHeaderRow->addWidget(mapAdd_, 0, Qt::AlignVCenter);
  mapHeaderRow->addWidget(mapRemove_, 0, Qt::AlignVCenter);
  connect(destinationsButton_, &QToolButton::clicked, this,
          &InstrumentPanel::openDestinationsDialog);
  keyMapColumn->addLayout(mapHeaderRow);
  connect(mapAdd_, &QToolButton::clicked, this, &InstrumentPanel::onAddMapRow);
  connect(mapRemove_, &QToolButton::clicked, this, &InstrumentPanel::onRemoveMapRow);

  keyMapBody_ = new QWidget(keyMapSection_);
  auto* mapBodyRow = new QHBoxLayout(keyMapBody_);
  mapBodyRow->setContentsMargins(0, 0, 0, 0);
  mapBodyRow->setSpacing(metrics::kPad);

  // THE STRIPS COLUMN. `stripsHost_` is rebuilt wholesale on a selection/kind/model change (its first child
  // is the column-caption row); the controls inside a strip write the model without rebuilding it.
  stripsHost_ = new QWidget(keyMapBody_);
  stripsHost_->setFixedWidth(kStripsColumnWidth);
  stripsLayout_ = new QVBoxLayout(stripsHost_);
  stripsLayout_->setContentsMargins(0, 0, 0, 0);
  stripsLayout_->setSpacing(4);
  stripHeader_ = nullptr;
  // NO STRETCH: the column is exactly as wide as the controls it holds (see kStripsColumnWidth), so the
  // strips end after the REVERB switch instead of running on to the preview.
  mapBodyRow->addWidget(stripsHost_, 0, Qt::AlignTop);

  // THE ENVELOPE PREVIEW, at the right of the strips: the highlighted row's real ADSR curve, stepped by the
  // same level generator the audio uses (EnvelopePreview owns that drawing). It takes the row's remaining
  // width AND the column's spare height — the user asked for it LARGER now that the strips no longer eat
  // the space - with a minimum so a narrow pane still shows a real curve.
  previewColumn_ = new QWidget(keyMapBody_);
  previewColumn_->setMinimumWidth(kPreviewColumnWidth);
  auto* previewLayout = new QVBoxLayout(previewColumn_);
  previewLayout->setContentsMargins(0, 0, 0, 0);
  previewLayout->setSpacing(metrics::kPadSmall);
  previewHeading_ = new QLabel(previewColumn_);
  previewHeading_->setObjectName(QStringLiteral("panelHeader"));
  previewLayout->addWidget(previewHeading_);
  envelopePreview_ = new EnvelopePreview(theme_, previewColumn_);
  // BIGGER, BUT NOT SO BIG IT READS AS EMPTY: the user asked for the envelope to grow now the strips no
  // longer eat the width, and its height is capped so the curve keeps a readable slope and the space below
  // stays free for the further information that goes there ("then of course below it we'll find more info
  // we can put in that blank spot").
  envelopePreview_->setMinimumHeight(kPreviewMinHeight);
  envelopePreview_->setMaximumHeight(kPreviewMaxHeight);
  envelopePreview_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  previewLayout->addWidget(envelopePreview_);
  previewCaption_ = new QLabel(previewColumn_);
  previewCaption_->setObjectName(QStringLiteral("previewCaption"));
  previewCaption_->setWordWrap(true);
  previewLayout->addWidget(previewCaption_);
  // THE SPACE BELOW THE CAPTION IS DELIBERATELY LEFT EMPTY for that further information.
  previewLayout->addStretch(1);
  mapBodyRow->addWidget(previewColumn_, 1);
  keyMapColumn->addWidget(keyMapBody_);

  keyMapHint_ = new QLabel(keyMapSection_);
  keyMapHint_->setObjectName(QStringLiteral("mapHint"));
  keyMapHint_->setWordWrap(true);
  keyMapHint_->setContentsMargins(0, metrics::kPadSmall, 0, metrics::kPadSmall);
  keyMapColumn->addWidget(keyMapHint_);
  detailColumn->addWidget(keyMapSection_);

  // ---- 3b. THE TRACKER INSTRUMENT: ENVELOPES + INITIAL FILTER (docs/221) ---------------------------
  //
  // Only an instrument whose source carries tracker envelopes (an Impulse Tracker import) shows anything
  // here; `refreshEnvelopeSection` hides the whole section otherwise. The three envelopes are the
  // instrument's own data and are written back into the exported module, so the tab edits the file, and
  // the initial cutoff/resonance are the instrument's IFC/IFR switch + values.
  buildEnvelopeSection(details);
  buildFmSection(details);

  // ---- 4. THE SAMPLE VIEW, below the map. It owns the sample list in its own right-hand column and the
  // waveform under it; the old EnvelopePane that stood between them is gone (its eight read-only knobs are
  // now the strips' editable knobs, and its curve is the preview above).
  sampleView_ = new SampleViewPane(theme_, details);
  sampleView_->setVisible(false);
  sampleView_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  connect(sampleView_, &SampleViewPane::sampleSelected, this, [this](int id) {
    // The user clicked a sample in the list. The pane has already shown its waveform; what follows from the
    // click is the sample the KEYBOARD numbers its keys with, and the preview when no map row is highlighted.
    currentSampleId_ = id;
    panelSample_ = id;
    pushKeyboardAssignments();
    updateEnvelopePreview();
    if (tab_ == 1) showSample(id);
    updateSummary();
  });
  detailColumn->addWidget(sampleView_, 1);
  // THE LOOP-START EDIT, PASSED UP RATHER THAN APPLIED. This panel holds a const view of the bank and the
  // shell owns it, so the panel reports the intent and the shell does the edit -- the same split the pane
  // documents, kept in one direction so there is exactly one writer to the bank.
  connect(sampleView_, &SampleViewPane::loopStartEdited, this, [this](int id, int block) {
    emit sampleLoopStartEdited(id, block);
  });
  connect(sampleView_, &SampleViewPane::sampleImportRequested, this,
          &InstrumentPanel::sampleImportRequested);
  connect(sampleView_, &SampleViewPane::pwmPulseSettingsEdited, this,
          [this](double minDuty, double maxDuty, double lfoHz, double updateHz) {
            emit pwmPulseSettingsEdited(minDuty, maxDuty, lfoHz, updateHz);
          });

  // THE PANE'S SLACK BELONGS AT THE BOTTOM on the Instruments tab; on the Samples tab `detailBottomSpacer_`
  // is hidden so `sampleView_` (and its right-hand sample list) stretches to the bottom of the pane.
  detailBottomSpacer_ = new QWidget(details);
  detailBottomSpacer_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
  detailBottomSpacer_->setAttribute(Qt::WA_TransparentForMouseEvents);
  detailColumn->addWidget(detailBottomSpacer_, 1);

  detailScroll->setWidget(details);

  // Every field commits on losing focus or on Enter. Committing per keystroke would fill the manifest's
  // dirty state with half-typed names and make "has the user changed anything" meaningless.
  connect(name_, &QLineEdit::editingFinished, this, [this] { commitFields(FieldEdit::Name); });
  connect(source_, &QLineEdit::editingFinished, this, [this] { commitFields(FieldEdit::Source); });
  connect(gmPatch_, &QLineEdit::editingFinished, this, [this] { commitFields(FieldEdit::Patch); });
  connect(gmDrumNote_, &QLineEdit::editingFinished, this, [this] { commitFields(FieldEdit::DrumNote); });
  // A CLICKED STEP BUTTON COMMITS AT ONCE TOO: the field's own arrow press changes the value, and the
  // model has to follow without waiting for a focus change.
  gmPatch_->setChanged([this](int) { commitFields(FieldEdit::Patch); });
  gmDrumNote_->setChanged([this](int) { commitFields(FieldEdit::DrumNote); });

  connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
    if (row < 0 || loading_) return;
    // The panel's own list is the INSTRUMENT list: on the Samples tab it is not shown, because the sample
    // list lives in the sample view's left column.
    if (tab_ == 0) {
      const int modelRow = row < static_cast<int>(listModelRows_.size()) ? listModelRows_[static_cast<std::size_t>(row)]
                                                                         : row;
      showInstrument(modelRow);
    }
  });

  // THE STANDARD SECTIONS START FROM THE DEFAULT DRIVER. `setOutputDriverId` is called by the shell on song
  // load; until then the modal's OUTPUT DRIVER line says "(unknown driver)" and its TARGET DRIVER picker
  // starts on the default profile.
  setOutputDriverId(std::string(akseq::config::defaultDriver().id));
  rebuildKeyMapStrips();
  updateEnvelopePreview();

  // ⚠ THE PANEL STYLES ITSELF, AND THAT IS NOT BELT-AND-BRACES. The shell's `applyTheme()` re-themes the
  // arrangement, the notation, the lanes and the MML view, but NOT this pane — `instruments_->setTheme()` has
  // no caller anywhere (`ui/shell.cpp:516-531`, `:691`). So everything this pane's stylesheet does was dead
  // code: the switch buttons' checked colour, the list's selection, and the rule that removes the square
  // drawn around each envelope value. It is styled here, with the theme the constructor was handed, so the
  // pane's appearance does not depend on a call that never comes. `setTheme` stays the one styling path.
  setTheme(theme);

  updateSummary();
}

void InstrumentPanel::setTheme(const Theme& theme) {
  theme_ = theme;
  if (envelopePreview_ != nullptr) envelopePreview_->setTheme(theme);
  if (keyboard_ != nullptr) keyboard_->setTheme(theme);
  if (sampleView_ != nullptr) sampleView_->setTheme(theme);
  // The header's integer fields are NOT rebuilt by `rebuildKeyMapStrips` (they are the header, not the map),
  // so they are re-themed here — the strips' own ValueSpins are recreated with the new theme below.
  if (gmPatch_ != nullptr) gmPatch_->setTheme(theme);
  if (gmDrumNote_ != nullptr) gmDrumNote_->setTheme(theme);
  if (coarseKnob_ != nullptr) coarseKnob_->setTheme(theme);
  if (fineKnob_ != nullptr) fineKnob_->setTheme(theme);
  if (trackerCurve_ != nullptr) trackerCurve_->setTheme(theme);
  if (trackerCutoffField_ != nullptr) trackerCutoffField_->setTheme(theme);
  if (trackerResonanceField_ != nullptr) trackerResonanceField_->setTheme(theme);
  // THE TENTH-ARGUMENT LIMIT, measured 2026-10-25: this toolchain's Qt-6.12 variadic QString::arg does
  // not compile an 11-argument call (C2143 at the closing paren, even though the same expression is
  // error-free in an isolated TU). Ten arguments are fine, so the sheet is built with the ten the rules
  // use and the eleventh token (the faint row separator, whose colour lives in Theme::itemHairline per
  // the one-theme rule) is substituted afterwards — same output, same single theme source.
  QString sheet = QStringLiteral(
                    "QLabel { background: transparent; color: %1; }"
                    "QLabel#panelHeader { color: %2; font-weight: bold; font-size: " AKSEQ_QSS_PX_13 "; text-transform: uppercase; }"
                    "QLabel#formLabel { color: %1; font-weight: 600; font-size: " AKSEQ_QSS_PX_11 "; text-transform: uppercase; }"
                    "QLabel#previewCaption { color: %1; font-size: " AKSEQ_QSS_PX_10 "; }"
                    "QListWidget { background: %3; color: %2; border-right: 1px solid %5; border-top: none; border-bottom: none; border-left: none; font-size: " AKSEQ_QSS_PX_12 "; selection-background-color: %6; selection-color: %9; outline: none; }"
                    "QListWidget::item { padding: 6px 12px; border-bottom: 1px solid %11; color: %2; }"
                    "QListWidget::item:hover { background: %4; color: %9; }"
                    "QListWidget::item:selected, QListWidget::item:selected:active, QListWidget::item:selected:!active { background: %6; color: %9; font-weight: bold; }"
                    "QLineEdit { background: %4; color: %2; border: 1px solid %10; border-radius: 4px; padding: 4px 10px; min-height: 24px; font-size: " AKSEQ_QSS_PX_12 "; }"
                    "QLineEdit:focus { border: 1px solid %7; background: %4; color: %9; }"
                    // THE STRIP'S AND THE HEADER'S INTEGER FIELDS. `ValueSpin` is a QLineEdit that paints its
                    // own stacked up/down buttons (ui/value_spin.h); this rule only trims the horizontal
                    // padding so its `textMargins` reserve is the space the arrows actually use.
                    "QLineEdit#valueSpin { padding: 1px 2px; }"
                    "QWidget#stripKnobCell, QWidget#stripHeader, QWidget#knob { background: transparent; border: none; }"
                    "QWidget#fieldDivider { background: %10; }"
                    "QToolButton { background: %8; color: %2; border: 1px solid %10; border-radius: 4px; padding: 5px 14px; font-weight: 600; font-size: " AKSEQ_QSS_PX_11 "; margin-right: 2px; }"
                    "QToolButton:hover { background: %6; color: %9; border-color: %7; }"
                    "QToolButton:checked { background: %7; color: %9; border: 1px solid %7; font-weight: bold; }"
                    // THE SAMPLE CHOOSER. The colour of the CURRENT sample is set on the widget by the strip
                    // (the `color` here is the fallback); the popup's rows carry their colours as item data.
                    "QComboBox { background: %4; color: %2; border: 1px solid %10; border-radius: 4px; padding: 3px 8px; min-height: 22px; font-size: " AKSEQ_QSS_PX_12 "; }"
                    "QComboBox:focus { border: 1px solid %7; }"
                    "QComboBox::drop-down { border: none; width: 18px; }"
                    "QComboBox QAbstractItemView { background: %4; color: %2; border: 1px solid %10; selection-background-color: %6; selection-color: %9; }"
                    // THE REVERB SWITCH IS THE MAPPING MODAL'S ON/OFF DESIGN (its `mapNoiseBox`): a rounded
                    // checkbox whose label is on the LEFT and whose indicator is on the RIGHT, the indicator
                    // filling with the accent when on. The third, partially-checked state is "-1 = inherit the
                    // track's send", which a melodic region can really carry.
                    "QCheckBox#stripSwitch { color: %2; font-size: " AKSEQ_QSS_PX_11 "; spacing: 6px; background: transparent; }"
                    "QCheckBox#stripSwitch::indicator { width: 15px; height: 15px; border: 1px solid %10; border-radius: 4px; background: %3; }"
                    "QCheckBox#stripSwitch::indicator:checked { background: %7; border-color: %7; }"
                    "QCheckBox#stripSwitch::indicator:indeterminate { background: %3; border: 2px solid %7; }")
                    .arg(theme_.textDim.name(),         // %1
                         theme_.textPrimary.name(),     // %2
                         theme_.paneBg.name(),          // %3
                         theme_.panelAltBg.name(),      // %4
                         theme_.border.name(),          // %5
                         theme_.controlBgHover.name(),  // %6
                         theme_.accent.name(),          // %7
                         theme_.controlBg.name(),       // %8
                         theme_.textOnAccent.name())    // %9
                    .arg(theme_.borderStrong.name());  // %10 (every occurrence)
  // %11 is the faint row separator whose colour lives in Theme::itemHairline (one-theme rule). It is
  // substituted here rather than passed as a twelfth arg: this toolchain rejects the itemHairline
  // expression when it sits inside the variadic arg list (C2143 at the closing paren; the identical
  // expression is error-free outside it). The output is the same and the colour still comes from Theme.
  sheet.replace(QStringLiteral("%11"), theme_.itemHairline.name(QColor::HexArgb));
  setStyleSheet(sheet);
  if (typeLabel_ != nullptr) typeLabel_->setFont(theme_.uiFont(-1, true));
  // THE STRIPS HOLD THEIR OWN THEME (border/selection fill) and their knobs are theme-coloured, so a theme
  // change rebuilds them; the preview and the panes above are re-themed directly.
  rebuildKeyMapStrips();
  updateEnvelopePreview();
  refreshEnvelopeSection();
  refreshFmSection();
  updateSummary();
}


void InstrumentPanel::setBank(std::shared_ptr<const akseq::play::AkaoBank> bank,
                              const akseq::config::InstrumentNames& names) {
  // THE OWNER GOES WITH THE VIEW (2026-11-15): the body keeps its raw `bank_` view of the object, and the
  // owning handle keeps that object alive across the shell's reloads (see the header's note).
  bankOwner_ = std::move(bank);
  bank_ = bankOwner_.get();
  // A BANK-DERIVED MODEL: the list describes the BANK's programs again (the FF7 catalogue or the
  // importing game's own names). `setSourceModel` is the other shape, and it sets this false's opposite.
  modelOwnsList_ = false;
  // AND THE PREVIOUS CALLER'S SCHEME NOTE GOES WITH ITS MODEL: a bank-derived list names no source scheme, so
  // a stale "N64 source bank" over an FF7 catalogue would be a lie in the heading.
  headingNote_.clear();
  // BOTH panes that read hardware need the bank, and the waveform pane needs it before it can resolve
  // anything — the first version of this forgot to forward it and the pane reported "no bank parsed"
  // while the panel happily listed 99 samples. A pane with a dependency the parent holds has to be given
  // it in the same call that gives the parent its own.
  if (sampleView_ != nullptr) sampleView_->setBank(bankOwner_);
  const std::size_t count = bank_ == nullptr ? 0 : bank_->articulationCount();

  // THE BANK'S OWN NAMES WIN WHEN IT HAS THEM -- and this is the defect the user reported as "the instrument
  // bank itself only shows what song is loaded which is not how FF4 or FF7 does it".
  //
  // `names` is the FF7 NAME CATALOGUE: 128 PlayStation instruments ("Sine Wave Mid", "Bsine", "prophet",
  // "moog"), keyed by index. A SOURCE GAME'S OWN BANK carries the names of its own samples in
  // `articulationNames` -- `buildFf6BankForImport` fills all 71 from `FF6SNES/sample_library.json`, the same
  // file the namer writes -- and nothing here was reading them. MEASURED with `--snes-song 5 --replace-bank`:
  // the bank reported "71 articulation(s)" while the Samples tab was headed "SAMPLES (71)" and listed FF7's
  // names, sample 0 (an 84-byte BRR at 0x2000, unity key 77) being called "Sine Wave Mid".
  //
  // A PSF bank's `articulationNames` is EMPTY by construction (see that field's comment in `akao_bank.h`): the
  // FF7 bank's names live in the user's `instruments.json`, keyed by PROGRAM, which is exactly `names` here.
  // So the fallback is not a special case -- it is the FF7 path, unchanged.
  //
  // READ `bank_`, NOT THE `bank` PARAMETER. The owning handle above is filled with `std::move(bank)`, so the
  // parameter is NULL from that line on. This block and the layout below used to test the parameter, so every
  // bank-with-names session fell through to the FF7 catalogue AND its grouping was dropped: measured 2026-11-15
  // on `SMRPGSNES/101` (38 rows, 38 names, 38 layout rows in the bank) and on Lufia II 101 - the Instruments
  // pane read "INSTRUMENTS (128)" of "Sine Wave Mid / Bsine / prophet" with "no key map", which is the user's
  // "Lufia 2's instruments don't load correctly in the sequencer view" and "SMRPG is missing its drum kits".
  akseq::config::InstrumentNames effective = names;
  if (bank_ != nullptr && !bank_->articulationNames.empty()) {
    effective = akseq::config::InstrumentNames{};
    for (std::size_t i = 0; i < bank_->articulationNames.size(); ++i) {
      if (!bank_->articulationNames[i].empty()) {
        effective.set(static_cast<int>(i), bank_->articulationNames[i]);
      }
    }
  }

  // ONE call builds the model, so the names.json migration cannot be half-applied: every name attaches
  // to the SAMPLE at its index, and each instrument then defaults to its single assigned sample's name.
  //
  // THE BANK'S OWN GROUPING, WHEN IT HAS ONE (config/instrument_layout.h): FFX's WD bank owns one
  // instrument with a chain of key regions - a stereo piano is ten L/R pairs - so a 1:1 model lists
  // twenty rows ("WD 130 region 0 (instr 0)"...) for one instrument. Passing the layout makes the list
  // ONE instrument with its regions on `Instrument::regions`, which is what the KEY MAP section below
  // (and `pushKeyboardAssignments`) already renders; a bank with no grouping passes an empty list and
  // gets exactly the 1:1 model it always had.
  model_ = akseq::config::modelFromBank(
      count, effective, 128,
      bank_ == nullptr ? std::vector<akseq::config::BankInstrumentLayout>{} : bank_->instrumentLayout,
      bank_ == nullptr ? nullptr : &bank_->articulationSources);
  syncModelToBank();

  // The bank's own hardware numbers are copied into the sample records so a view can report them
  // without holding the bank — the same thing the Win32 shell did, for the same reason.
  if (bank_ != nullptr) {
    for (std::size_t i = 0; i < model_.samples.size() && i < count; ++i) {
      const auto& art = bank_->articulations[i];
      auto& sample = model_.samples[i];
      sample.spuStart = art.spuStart;
      sample.spuLoop = art.spuLoop;
      sample.unityKey = art.unityKey;
      sample.fineTuneCents = art.fineTuneCents;
    }
  }

  dirty_ = false;
  // THE BANK KNOWS WHICH GAME'S DEFINITION IT CAME FROM, even when the session has already been converted
  // to FF7. Prefer that id for the Source column; the shell's provenance id is the fallback for a bank that
  // predates this field.
  if (bank_ != nullptr && !bank_->sourceDriverId.empty()) sourceDriverId_ = bank_->sourceDriverId;
  // THE SOURCE COLUMN FOLLOWS THE SONG'S DEFINITION. The shell applies the FF7 target catalogue to this
  // pane for the mapping modal; without this re-read the Source box would show FF7's value for FF4, FF5 and
  // FF7 even though their own `instruments.json` (or bank) carries the answer.
  applyDefinitionSources();
  // The sample list is the sample view's left column now, and its rows come from the MODEL — the names are
  // the user's documentation, which the bank does not carry — so it is handed over here, in the same call
  // that gives the panel its own model.
  pushSampleList();
  rebuildList();
  // A TAB THAT SHOWS NOTHING IS INDISTINGUISHABLE FROM A BROKEN ONE. The Samples tab's list is the sample
  // view's (docs/19 item 4), so there is no `setCurrentRow(0)` to select the first sample for it as there is
  // for the instrument list — and without this the tab would open with no waveform, no envelope and no
  // number on any key. `showSample` on the first row is what the instrument list already does implicitly.
  //
  // IT RE-SHOWS THE **CURRENT** SAMPLE, not only the first one, and that is the fix for "I need to see the loop
  // line move when I change the loop": this function used to fire only while nothing was selected, so a bank
  // replaced under an already-selected sample (which is exactly what a loop edit does) left the waveform pane
  // drawing the PREVIOUS bank's decode and its old loop marker. Re-showing re-decodes through the new bank, so
  // the marker and the control are reading the same bank again.
  if (tab_ == 1 && !model_.samples.empty()) {
    const int wanted = currentSampleId_ >= 0 ? currentSampleId_ : model_.samples.front().id;
    showSample(wanted);
  }
  // THE STANDARD SECTIONS DESCRIBE THE MODEL THAT JUST ARRIVED, not the previous one. The list's own
  // selection signal normally rebuilds them through `showInstrument`; these two calls cover the states
  // where it does not fire (an empty model, or the Samples tab, whose list is the sample view's).
  rebuildKeyMapStrips();
  updateEnvelopePreview();
  updateSummary();
}

void InstrumentPanel::setSourceModel(const akseq::config::InstrumentModel& model,
                                     const QString& headingNote) {
  // THE SHELL'S MODEL REPLACES OURS WHOLESALE. This is the FF8/FF9 import path: the song's REAL
  // instruments, translated from the importer's source set by shell.cpp, whose records the synthesized
  // bank's programs cannot describe. The panel owns its copy, exactly as it owns the bank-derived one.
  model_ = model;
  // THE BANK'S GENESIS VOICES STILL DESCRIBE WHAT PLAYS. A source-model import (FF8/FF9/NDS) supplies the
  // instrument records, while the genesisPatches rows carry the FM patch a conversion just committed.
  if (bank_ != nullptr) akseq::play::copyBankGenesisPatchesToModel(*bank_, model_);
  // THE MODEL OWNS THE LIST FROM HERE ON. The synthesized bank carries `articulationNames`, so letting
  // `bankCarriesNames()` answer would make the list describe the bank's PROGRAMS instead of the source
  // instruments this model was built from — the two are different records by construction.
  modelOwnsList_ = true;
  // THE CALLER'S SCHEME, when it has one. The N64 document's rows are the built bank's own program/drum
  // identity, which the pane cannot derive from a name it did not build; the heading is where that is said.
  // An empty note is the FF8/FF9/IT case and adds nothing to the heading.
  headingNote_ = headingNote;
  dirty_ = false;
  instrumentRow_ = -1;
  currentSampleId_ = -1;
  panelSample_ = -1;
  pushSampleList();
  // The list's row 0 selects the first instrument (and rebuilds the two standard sections through
  // `showInstrument`); an empty model selects nothing, which the explicit calls below still describe.
  rebuildList();
  if (tab_ == 1 && !model_.samples.empty()) {
    const int firstId = model_.samples.front().id;
    if (firstId >= 0) showSample(firstId);
  }
  rebuildKeyMapStrips();
  updateEnvelopePreview();
  refreshEnvelopeSection();
  updateSummary();
}

void InstrumentPanel::setNativeSamples(std::vector<SampleViewPane::NativeSample> samples) {
  if (sampleView_ != nullptr) sampleView_->setNativeSamples(std::move(samples));
}

void InstrumentPanel::addImportedSample(int id, const QString& name,
                                        const SampleViewPane::NativeSample& sample) {
  if (sampleView_ != nullptr) {
    sampleView_->addNativeSample(sample);
    sampleView_->setSelectedSample(id);
  }
  // A MODEL ROW, because the Samples tab's list is built from `model_.samples` (pushSampleList). No
  // instrument is added: assigning it is the user's job, and inventing a program would claim a decision.
  akseq::config::Sample entry;
  entry.id = id;
  entry.name = name.toStdString();
  model_.samples.push_back(std::move(entry));
  pushSampleList();
  if (tab_ == 1) showSample(id);
  updateSummary();
}

void InstrumentPanel::applyInstrumentJson(const std::string& jsonText) {
  if (jsonText.empty()) {
    jsonStatus_ = QStringLiteral("(no file)");
    return;
  }
  // A BANK THAT DECLARES ITS OWN INSTRUMENTS DOES NOT TAKE A FOREIGN CATALOGUE.
  //
  // `instruments.json` is the FF7 TARGET catalogue: keyed by PROGRAM, with one entry per Akao program,
  // and `loadInstrumentJson` CREATES an instrument for every key the model does not already have (that
  // is what the file is for - an FF4/FF5 bank's programs). Applied to a bank whose ONE instrument owns
  // a chain of regions, it puts 127 invented rows back beside it and renames that instrument to FF7's
  // sample name: measured on FFX 102 In Zanarkand, where the pane went straight back to "INSTRUMENTS
  // (128)" with "Sine Wave Mid" over the piano's 20 key-map rows. The bank's instruments are the source
  // document's own records, so they are what the pane shows; the catalogue still reaches the shell's
  // model, which is the set a conversion maps INTO.
  if (bankDeclaresInstrumentGroups()) {
    jsonStatus_ = QStringLiteral("skipped (the bank declares its own instruments)");
    updateSummary();
    return;
  }
  std::string error;
  // Tolerant by design (core's own contract): a file with a few bad lines still applies the rest and reports
  // what it could not read, because a documentation file that half-loads is more useful than one that is
  // refused whole.
  const bool ok = akseq::config::loadInstrumentJson(jsonText, model_, &error);
  jsonStatus_ = ok ? QStringLiteral("applied") : QStringLiteral("refused");
  // THE TARGET CATALOGUE MUST NOT REPLACE THE SONG'S OWN SOURCE. The shell applies the FF7 set here for
  // the mapping modal; FF4/FF5/FF7 have their own `instruments.json` answer, so re-read it after the
  // overlay. (FF6/CT have no file; their bank sources are displayed by `showInstrument`.)
  if (ok) applyDefinitionSources();
  if (!ok) {
    // NOTHING IS SAID TO THE USER ABOUT A REFUSAL, and that is a catalog gap rather than a decision: there is
    // no key for "the instruments file could not be read". The report carries the state instead of inventing
    // an English sentence.
    updateSummary();
    return;
  }
  // The list labels carry names and the sample view carries labels and GM metadata, so both are rebuilt from
  // the model that just changed rather than patched field by field. The SELECTION is held across the rebuild:
  // `rebuildList` selects row 0, which would move the user's instrument out from under them.
  const int keepRow = instrumentRow_;
  const int keepSample = currentSampleId_;
  loading_ = true;
  rebuildList();
  loading_ = false;
  pushSampleList();
  // Re-show the selection so the fields display what the file just supplied instead of the -1 the model held
  // a moment ago.
  if (tab_ == 0 && keepRow >= 0 && keepRow < static_cast<int>(model_.instruments.size())) {
    showInstrument(keepRow);
  } else if (tab_ == 1 && keepSample >= 0) {
    showSample(keepSample);
  }
  // The docs supply key maps too (a manifest can carry regions and drum records), so the standard
  // sections are rebuilt from the model that just changed rather than left describing the old one.
  rebuildKeyMapStrips();
  updateEnvelopePreview();
  updateSummary();
}

void InstrumentPanel::applyManifest(const std::string& manifestText) {
  // THE SAME SHAPE AS `applyInstrumentJson`, deliberately: read through core's own parser, rebuild the
  // views from the model rather than patching fields, and hold the selection across the rebuild. Two
  // loaders with two behaviours is how one control ends up describing a different model than another.
  if (manifestText.empty()) return;
  std::string error;
  // Core's contract: a manifest with a few bad lines still applies the rest and REPORTS them. The pane
  // does not print, so the errors are kept where the summary can carry them.
  const bool ok = akseq::config::parseManifest(manifestText, model_, &error);
  jsonStatus_ = ok ? QStringLiteral("manifest applied") : QStringLiteral("manifest refused");
  if (!ok) {
    updateSummary();
    return;
  }
  const int keepRow = instrumentRow_;
  const int keepSample = currentSampleId_;
  loading_ = true;
  rebuildList();
  loading_ = false;
  pushSampleList();
  if (tab_ == 0 && keepRow >= 0 && keepRow < static_cast<int>(model_.instruments.size())) {
    showInstrument(keepRow);
  } else if (tab_ == 1 && keepSample >= 0) {
    showSample(keepSample);
  }
  // THE MANIFEST IS WHERE A USER'S KEY MAP AND DRUM KIT ARE PERSISTED, so the standard sections are
  // rebuilt from the model that just changed — a row added before the save has to appear after it.
  rebuildKeyMapStrips();
  updateEnvelopePreview();
  updateSummary();
}

namespace {

// THE NAME TO SHOW FOR A BANK ARTICULATION: the BANK's own when it carries one, otherwise the model's.//
// The model's sample names come from the FF7 name catalog looked up BY INDEX, so a bank whose articulations
// are not FF7 programs gets FF7's names for them - with Replace Soundbank, FF4's strings (articulation 0)
// was shown as "Sine Wave Mid", FF7 program 0's name. `AkaoBank::nameForArticulation` returns empty for a
// bank that carries no names, so this falls back rather than replacing one wrong name with another.
//
// ONE FUNCTION, because the sample list and the Name field describe the same sample and must not disagree.
// They did for exactly one build - the list fixed, the field not - which is how this was caught.
std::string displayedSampleName(const akseq::play::AkaoBank* bank, std::size_t index,
                                const std::string& modelName) {
  if (bank != nullptr) {
    const std::string bankName = bank->nameForArticulation(index);
    if (!bankName.empty()) return bankName;
  }
  return modelName;
}

}  // namespace

void InstrumentPanel::syncModelToBank() {
  if (bank_ == nullptr) return;
  akseq::play::alignModelInstrumentsToBank(*bank_, model_);
  akseq::play::copyBankGenesisPatchesToModel(*bank_, model_);
}

void InstrumentPanel::setUsedSampleIds(std::vector<int> sampleIds) {
  std::sort(sampleIds.begin(), sampleIds.end());
  sampleIds.erase(std::unique(sampleIds.begin(), sampleIds.end()), sampleIds.end());
  usedSampleIds_ = std::move(sampleIds);
  pushSampleList();
  updateSummary();
}

QString InstrumentPanel::sampleUsageSummary() const {
  QString ids;
  for (std::size_t i = 0; i < usedSampleIds_.size() && i < 24; ++i) {
    if (i > 0) ids += QLatin1Char(',');
    ids += QString::number(usedSampleIds_[i]);
  }
  return QStringLiteral("usedSamples=%1 ids=%2 %3")
      .arg(usedSampleIds_.size())
      .arg(ids)
      .arg(sampleView_ != nullptr ? sampleView_->usedSampleSummary()
                                  : QStringLiteral("usedRows=0"));
}

void InstrumentPanel::pushSampleList() {
  if (sampleView_ == nullptr) return;
  std::vector<SampleViewPane::Entry> entries;
  entries.reserve(model_.samples.size());
  for (std::size_t i = 0; i < model_.samples.size(); ++i) {
    const auto& sample = model_.samples[i];
    const std::string name = displayedSampleName(bank_, i, sample.name);
    const bool used =
        std::find(usedSampleIds_.begin(), usedSampleIds_.end(), sample.id) != usedSampleIds_.end();
    // The same row format the panel's own instrument list uses (a zero-padded id, then the name), so the
    // two lists read as one vocabulary rather than two.
    QString label = QStringLiteral("%1").arg(sample.id, 3, 10, QLatin1Char('0'));
    if (!name.empty()) label += QStringLiteral("  %1").arg(QString::fromStdString(name));
    if (used) label.prepend(QStringLiteral("* "));
    // The hardware numbers travel as the row's TOOLTIP. They used to be a "Sample Details" block in this
    // pane (docs/19 item 5 removes it: "it's basically just a repeat of what's in the Samples tab"), but the
    // numbers themselves are read from the bank rather than inferred, so they stay reachable on hover.
    // Every WORD here is the catalog's own (`instrument.start`, `.loop`, `.unity`, `.finetune`,
    // `.gmbank`); only the layout, the hex formatting and the `cents` unit are code, because a catalog value
    // is ONE line (tools/locgen reads `key = text` line by line) and this readout is five.
    QString tip =
        QStringLiteral("SPU %1 0x%2\n%3 0x%4\n%5 %6\n%7 %8 cents\n%9 %10")
            .arg(QString::fromStdString(akseq::loc::tr("instrument.start")))
            .arg(sample.spuStart, 0, 16)
            .arg(QString::fromStdString(akseq::loc::tr("instrument.loop")))
            .arg(sample.spuLoop, 0, 16)
            .arg(QString::fromStdString(akseq::loc::tr("instrument.unity")))
            .arg(sample.unityKey)
            .arg(QString::fromStdString(akseq::loc::tr("instrument.finetune")))
            .arg(sample.fineTuneCents)
            .arg(QString::fromStdString(akseq::loc::tr("instrument.gmbank")))
            .arg(sample.generalMidiBank);
    if (used) {
      tip += QLatin1Char('\n');
      tip += QString::fromStdString(akseq::loc::tr("sample.used.hint"));
    }
    entries.push_back({sample.id, label, tip, used});
  }
  sampleView_->setSampleList(entries);
  // The highlighted row is the sample the pane has RESOLVED to show: on tab 1 that is `currentSampleId_`
  // when valid, and on tab 0 it is the instrument's resolved sample `panelSample_`.
  sampleView_->setSelectedSample(tab_ == 1 && currentSampleId_ >= 0 ? currentSampleId_ : panelSample_);
}

void InstrumentPanel::pushKeyboardAssignments() {
  if (keyboard_ == nullptr) return;
  std::vector<KeyboardPane::KeyAssignment> ranges;
  if (tab_ == 1) {
    const int activeSample = (sampleView_ != nullptr && sampleView_->selectedSample() >= 0)
                                 ? sampleView_->selectedSample()
                                 : (currentSampleId_ >= 0 ? currentSampleId_ : panelSample_);
    if (activeSample >= 0) {
      ranges.push_back({KeyboardPane::kFirstKey, KeyboardPane::kFirstKey + KeyboardPane::kKeyCount - 1,
                        activeSample});
    }
    keyboard_->setKeyAssignments(ranges);
    return;
  }
  const akseq::config::Instrument* instrument = selectedInstrument();
  if (instrument != nullptr && instrument->kind == akseq::config::InstrumentKind::Drum &&
      !instrument->drumRecords.empty()) {
    // A KIT IS KEYED BY THE WRITTEN KEY: one range for each used record, so the key bed shades and numbers
    // exactly the keys this kit defines (an FF8 kit may leave silent keys between used ones).
    for (const akseq::config::InstrumentDrumRecord& record : instrument->drumRecords) {
      if (record.key < KeyboardPane::kFirstKey ||
          record.key >= KeyboardPane::kFirstKey + KeyboardPane::kKeyCount || record.sample < 0) {
        continue;
      }
      ranges.push_back({record.key, record.key, record.sample});
    }
  } else if (instrument != nullptr &&
             instrument->kind != akseq::config::InstrumentKind::Drum &&
             !instrument->regions.empty()) {
    // A KEY-SPLIT MULTISAMPLE: one range per region, first match wins in the model and the painting follows
    // the same ranges. A region that names no sample paints nothing.
    for (const akseq::config::InstrumentRegion& region : instrument->regions) {
      if (region.sample < 0) continue;
      const int low = std::max(KeyboardPane::kFirstKey,
                               std::min(region.lowKey, region.highKey));
      const int high = std::min(KeyboardPane::kFirstKey + KeyboardPane::kKeyCount - 1,
                                std::max(region.lowKey, region.highKey));
      if (low <= high) ranges.push_back({low, high, region.sample});
    }
  }
  if (ranges.empty() && panelSample_ >= 0) {
    // ONE SAMPLE, THE WHOLE KEYBOARD. docs/19 item 4's FF7 rule: an instrument with no key map is one
    // assigned sample over the entire keyboard.
    ranges.push_back({KeyboardPane::kFirstKey, KeyboardPane::kFirstKey + KeyboardPane::kKeyCount - 1,
                      panelSample_});
  }
  keyboard_->setKeyAssignments(ranges);
}

void InstrumentPanel::markSaved() {
  // Only clears if the shell actually wrote something, and the shell only calls this on success — so this
  // is one line rather than a state machine. `updateSummary` is what redraws the marker.
  dirty_ = false;
  updateSummary();
}

void InstrumentPanel::selectSampleForCheck(int id) {
  // THE SAME PATH A SAMPLE-LIST CLICK TAKES (docs/175 WP-I): choose the Samples tab, then the pane's own
  // selection, which updates the metadata, the waveform and `setArticulation` -- the call that decides
  // whether the PWM Pulse group is offered for this row.
  setTab(1);
  showSample(id);
}

void InstrumentPanel::selectInstrumentForCheck(int row) {
  // THE SAME PATH AN INSTRUMENT-LIST CLICK TAKES: the Instruments tab, then the list's own current row (its
  // signal calls `showInstrument`). A row outside the list falls back to the direct path so a check on an
  // unbuilt list still reaches the model.
  setTab(0);
  if (list_ != nullptr && row >= 0 && row < list_->count()) {
    list_->setCurrentRow(row);
  } else {
    showInstrument(row);
  }
}

void InstrumentPanel::selectEnvelopeKindForCheck(int kind) {
  trackerEnvelopeKind_ = std::clamp(kind, 0, 2);
  refreshEnvelopeSection();
}

void InstrumentPanel::selectPwmSampleForCheck() {
  if (sampleView_ == nullptr || bank_ == nullptr || !bank_->pwmPulse.has_value()) return;
  // THE ROW'S IDENTITY IS ITS MEASURED SPU START (`AkaoBank::PwmPulse::startAddress`), not an index
  // convention: the PWM row is appended to the bank with no model sample of its own, so the search is over
  // the bank's articulations. `setArticulation` is the same call a list click reaches through
  // `showResolvedSample`, and it is what makes the pane offer the "Chrono Trigger PWM Pulse" group.
  const std::uint32_t pwmStart = bank_->pwmPulse->startAddress;
  for (std::size_t i = 0; i < bank_->articulationCount(); ++i) {
    if (bank_->articulations[i].spuStart != pwmStart) continue;
    const int index = static_cast<int>(i);
    setTab(1);
    currentSampleId_ = index;
    panelSample_ = index;
    sampleView_->setArticulation(index);
    sampleView_->setSelectedSample(index);
    pushKeyboardAssignments();
    return;
  }
}

void InstrumentPanel::setTab(int tab) {
  if (tab_ == tab) return;
  const int prevInstrumentRow = instrumentRow_;
  tab_ = tab;
  // THE SAMPLE LIST IS NOT IN THIS PANEL'S LEFT COLUMN ANY MORE (docs/19 item 4). On the Samples tab the
  // list column would be a second copy of the list the sample view already shows in its own left column, so
  // it is hidden — and on the Instruments tab it is the instrument list, which is what that column is for.
  // `applyColumnVisibility` consults the LOADED state as well, so a tab change cannot bring the column back
  // while there is no song.
  applyColumnVisibility();
  if (typeBlock_ != nullptr) typeBlock_->setVisible(tab_ == 0);
  if (sampleView_ != nullptr) sampleView_->setVisible(tab_ == 1);
  if (detailBottomSpacer_ != nullptr) detailBottomSpacer_->setVisible(tab_ == 0);
  // THE FF8/FF9 STANDARD'S TWO SECTIONS LIVE ON THE INSTRUMENTS TAB, exactly as the Type switch does.
  // They describe one instrument's map and one driver's capability table, which are instrument-tab facts;
  // on the Samples tab they would be describing a sample selection they do not follow.
  if (keyMapSection_ != nullptr) keyMapSection_->setVisible(tab_ == 0);
  if (destinationsButton_ != nullptr) destinationsButton_->setVisible(tab_ == 0);
  rebuildList();
  if (tab_ == 1) {
    const bool validModelSample =
        currentSampleId_ >= 0 && model_.sampleById(currentSampleId_) != nullptr;
    const bool validBankSample =
        currentSampleId_ >= 0 && bank_ != nullptr &&
        currentSampleId_ < static_cast<int>(bank_->articulationCount());
    const int targetId = (validModelSample || validBankSample)
                             ? currentSampleId_
                             : (!model_.samples.empty() ? model_.samples.front().id : -1);
    if (targetId >= 0 && model_.sampleById(targetId) != nullptr) {
      showSample(targetId);
    } else if (targetId >= 0) {
      currentSampleId_ = targetId;
      showResolvedSample(targetId);
      if (sampleView_ != nullptr) sampleView_->setSelectedSample(targetId);
    } else {
      pushKeyboardAssignments();
    }
  } else {
    int keepRow = list_->count() > 0 ? 0 : -1;
    for (int row = 0; row < static_cast<int>(listModelRows_.size()); ++row) {
      if (listModelRows_[static_cast<std::size_t>(row)] == prevInstrumentRow) {
        keepRow = row;
        break;
      }
    }
    if (keepRow >= 0) {
      if (list_->currentRow() != keepRow) {
        list_->setCurrentRow(keepRow);
      } else {
        showInstrument(keepRow);
      }
    } else {
      pushKeyboardAssignments();
    }
  }
  updateMapButtons();
  updateInstrumentTuningWidgets();
  // THE GAIN READOUT IS AN INSTRUMENTS-TAB FACT, so a tab change shows or hides it with the rest of that
  // tab's block (the Samples tab has no instrument GAIN to state).
  updateGainReadout();
  // The tracker envelope section is an Instruments-tab fact too (docs/221).
  refreshEnvelopeSection();
}

void InstrumentPanel::setLoadedState(bool loaded) {
  // SWAP, DO NOT STACK. The message replaces the body rather than sitting above it: with the body visible
  // there is a list, four knob columns and a waveform all showing nothing, and the sentence has to compete
  // with them for meaning. The heading stays, because it says what the pane is.
  loaded_ = loaded;
  if (nothing_ != nullptr) nothing_->setVisible(!loaded);
  if (body_ != nullptr) body_->setVisible(loaded);
  // The list column is NOT touched here. Its visibility depends on BOTH this fact and which tab is showing
  // (`listColumn_` is hidden on the Samples tab), and two functions writing one property is how the empty
  // label ended up invisible while its pane was on screen — `setTab` ran afterwards and restored the list
  // column, and the swap above had already been undone. `setTab` owns that property and consults `loaded_`.
  applyColumnVisibility();
  // ADD is a model edit, and there is no model of a song to edit while none is loaded. The two standard
  // sections themselves are inside `body_`, so hiding the body hides them as it does every other section.
  updateMapButtons();
  refreshEnvelopeSection();
}

void InstrumentPanel::applyColumnVisibility() {
  // ONE function decides the two column visibilities, from the two facts that govern them. Called from
  // `setTab` and from `setLoadedState`, so neither can leave the pane in a state the other would not.
  if (listColumn_ != nullptr) listColumn_->setVisible(loaded_ && tab_ == 0);
}

void InstrumentPanel::rebuildList() {
  loading_ = true;
  list_->clear();
  listModelRows_.clear();

  // THE SAMPLES TAB HAS NO LIST HERE. Its list is the sample view's left column, which `pushSampleList`
  // fills and which reports its own selection through `sampleSelected`. The panel's own list is the
  // INSTRUMENT list and is only built on the Instruments tab.
  if (tab_ == 0) {
    // WHOSE INSTRUMENTS THIS LIST IS.
    //
    // The user's report: "when playing back an FF4 song with replaced instruments that it's still showing
    // FF7's instrument names." The model is built by `modelFromBank` from the FF7 NAME CATALOG, so it holds
    // 128 records named after FF7 programs; when the loaded bank is the FF4 one - which carries its OWN
    // names, one per articulation - that list describes a different instrument set than the one playing.
    //
    // So when the bank carries names, THE BANK IS THE LIST: one row per program the bank's own
    // `programMap` selects (the FF4 sample ids, which is what a ProgramChange in an imported FF4 song
    // carries), named from `nameForArticulation` at the articulation `articulationForProgram` resolves. A
    // PSF bank carries no articulation names and is listed exactly as before, all 128 programs - the
    // FF7 catalogue IS its name source, and that is correct rather than a fallback.
    const bool bankOwnsTheList = bankCarriesNames();
    const std::vector<int> programs = listedPrograms();

    // `app.tab.instruments` is the catalog's own word for this list (the sidebar tab uses it too); the count
    // and the brackets are layout. The count is the number of ROWS, so "the full bank" is a number the user
    // can check against the bank rather than a claim. `listHeading` appends the source scheme when the caller's
    // model carries one, so a row that reads "N64 program 0" is explained above it.
    heading_->setText(listHeading(static_cast<int>(programs.size())));
    for (std::size_t rowIndex = 0; rowIndex < programs.size(); ++rowIndex) {
      const int program = programs[rowIndex];
      // THE NAME, IF THERE IS ONE. A blank list of bare numbers is unreadable — the earlier version
      // labelled a row with the number alone, so 128 rows all looked the same and the list said nothing.
      // The bank's name comes first when there is one; the model's own resolution (the instrument's name,
      // else the number) is the fallback, and falling back to the number is honest while showing nothing is
      // not.
      QString name;
      if (bankOwnsTheList && !bankDeclaresInstrumentGroups()) {
        // A PER-SONG MAP HAS NO SAY IN THE LIBRARY LIST: the row IS an articulation index there, so asking
        // `articulationForProgram` would answer with a different song's slot for that number and put the wrong
        // name on the row. See `listedPrograms`.
        const std::size_t articulation =
            bank_->programMapIsPerSong ? static_cast<std::size_t>(program)
                                       : bank_->articulationForProgram(program);
        name = QString::fromStdString(bank_->nameForArticulation(articulation)).trimmed();
      }
      // THE RECORD THIS ROW DESCRIBES. With a caller-built model (`setSourceModel`) the list IS the model
      // in order, so row == index; a bank-derived model is keyed by program. One lookup, used for the
      // label fallback AND the tooltip, so a row cannot name itself from one record and describe another.
      const akseq::config::Instrument* record =
          modelOwnsList_ && rowIndex < model_.instruments.size()
              ? &model_.instruments[rowIndex]
              : model_.instrumentForProgram(program);
      if (name.isEmpty()) {
        name = record != nullptr && !record->name.empty()
                   ? QString::fromStdString(record->name).trimmed()
                   : QString::fromStdString(model_.labelForProgram(program)).trimmed();
      }
      QString label = QStringLiteral("%1").arg(program, 3, 10, QLatin1Char('0'));
      if (!name.isEmpty() && name != QString::number(program)) {
        label += QStringLiteral("  %1").arg(name);
      }
      auto* item = new QListWidgetItem(label, list_);
      // Row == program in both bank-derived shapes (`modelFromBank` records every program 0..127 in order,
      // and the bank's rows are program numbers themselves); a caller-built model is row == index, which
      // is the other shape. Either way the tooltip's record is the one `showInstrument` will read for
      // this row.
      if (record != nullptr) {
        item->setToolTip(instrumentTip(*record));
      }
      int modelRow = rowIndex < model_.instruments.size() ? static_cast<int>(rowIndex) : -1;
      if (!modelOwnsList_ && !bankDeclaresInstrumentGroups()) {
        if (const akseq::config::Instrument* found = model_.instrumentForProgram(program)) {
          modelRow = static_cast<int>(found - model_.instruments.data());
        }
      }
      if (modelRow < 0 || modelRow >= static_cast<int>(model_.instruments.size())) modelRow = 0;
      listModelRows_.push_back(modelRow);
    }
  }

  loading_ = false;
  if (list_->count() > 0) list_->setCurrentRow(0);
  // THE LIST, PRINTED, for a headless check: the names in the widget are the thing the user is looking at,
  // and a screenshot alone cannot be grepped for "no FF7 name appears". Inert unless the variable is set.
  if (qEnvironmentVariableIsSet("AKSEQ_INSTRUMENT_LIST_DUMP")) {
    std::printf("instrument list: %d row(s), names from %s\n", list_->count(),
                modelOwnsList_ ? "the caller's model"
                               : bankCarriesNames() ? "the loaded bank" : "the FF7 catalogue");
    for (int i = 0; i < list_->count(); ++i) {
      std::printf("  [%2d] %s\n", i, list_->item(i)->text().toUtf8().constData());
    }
    std::fflush(stdout);
  }
  updateSummary();
}

bool InstrumentPanel::bankCarriesNames() const {
  // THE CALLER'S MODEL OWNS THE LIST WHEN IT CAME FROM `setSourceModel`. An FF8/FF9 import's synthesized
  // bank DOES carry articulationNames ("FF8 program 0 (art 64)"), so answering from the bank here would
  // make the list describe the bank's programs instead of the source instruments the caller handed over.
  // Samples' names may still come from the bank; only the instrument list is the model's.
  if (modelOwnsList_) return false;
  if (bank_ == nullptr) return false;
  for (std::size_t i = 0; i < bank_->articulationCount(); ++i) {
    if (!bank_->nameForArticulation(i).empty()) return true;
  }
  return false;
}

bool InstrumentPanel::bankDeclaresInstrumentGroups() const {
  // THE SOURCE'S OWN GROUPING, not a guess from the names: `instrumentLayout` is filled only by an
  // importer that read such records (FFX's WD bank today). It says "this bank's instruments own key
  // regions", which is the one fact that decides whether one row per program is a lie.
  return bank_ != nullptr && !bank_->instrumentLayout.empty();
}

std::vector<int> InstrumentPanel::listedPrograms() const {
  std::vector<int> programs;
  if (bankCarriesNames()) {
    // A DECLARED GROUPING IS THE LIST, ONE ROW PER SOURCE INSTRUMENT. This is the user's "not 20
    // different regions in the list.. it should be one piano instrument with all samples assigned to
    // it": FFX's WD bank carries names AND a layout, so the name branch below used to walk `programMap`
    // - which is identity, one entry per articulation - and list 20 rows for one piano. The model already
    // holds the grouping (one instrument per layout entry, in layout order), so its programs ARE the
    // rows and no second derivation can disagree with the heading's count.
    if (bankDeclaresInstrumentGroups()) {
      programs.reserve(model_.instruments.size());
      for (const akseq::config::Instrument& instrument : model_.instruments) {
        programs.push_back(instrument.program);
      }
      return programs;
    }
    // A PER-SONG MAP CANNOT DESCRIBE THE BANK, so the LIBRARY is the list. FF6 fills `programMap` from ONE
    // song's slot table (`$DC`'s operand is an SRCN and its meaning is per song), so walking the map showed the
    // 15 programs that song names and hid the other 56 of the bank's 71 samples -- the user's "the instrument
    // bank itself only shows what song is loaded which is not how FF4 or FF7 does it". FF4's map is the bank's
    // own, so it keeps the walk below and lists everything it can play.
    if (bank_->programMapIsPerSong) {
      programs.reserve(bank_->articulationCount());
      for (std::size_t i = 0; i < bank_->articulationCount(); ++i) programs.push_back(static_cast<int>(i));
      return programs;
    }
    // THE BANK'S OWN INSTRUMENTS, in program order. `programMap` is keyed by the number a ProgramChange
    // carries (the FF4 sample id) and valued by the articulation it selects, so the entries that are not -1
    // are exactly the instruments this bank can play.
    for (std::size_t program = 0; program < bank_->programMap.size(); ++program) {
      const std::int32_t articulation = bank_->programMap[program];
      if (articulation >= 0 && static_cast<std::size_t>(articulation) < bank_->articulationCount()) {
        programs.push_back(static_cast<int>(program));
      }
    }
    return programs;
  }
  programs.reserve(model_.instruments.size());
  for (const auto& instrument : model_.instruments) programs.push_back(instrument.program);
  return programs;
}

void InstrumentPanel::showInstrument(int row) {
  // By row/index, for the reason commitFields records: the list mirrors `model_.instruments` in order.
  if (row < 0 || row >= static_cast<int>(model_.instruments.size())) {
    instrumentRow_ = -1;
    // Nothing is selected, so the standard sections must describe nothing rather than the instrument
    // that was selected before (a stale map under an empty selection reads as a different instrument).
    rebuildKeyMapStrips();
    updateEnvelopePreview();
    refreshEnvelopeSection();
    refreshVibratoSection();
    refreshFmSection();
    updateSummary();
    return;
  }
  const auto& instrument = model_.instruments[static_cast<std::size_t>(row)];
  instrumentRow_ = row;

  loading_ = true;
  // THE NAME FIELD FOLLOWS THE SAME RULE AS THE LIST ROW IT BELONGS TO. When the loaded bank carries its own
  // articulation names, the list shows those; a field beside it still reading the FF7 catalogue would make
  // the two controls disagree about the instrument the user just clicked — the "still showing FF7's
  // instrument names" report, one control over.
  //
  // A DECLARED GROUPING IS THE ONE EXCEPTION: the row IS an instrument there, so its NAME is the source's
  // instrument name ("WD 130 instrument 0"), not the name of the articulation its program happens to
  // resolve to (region 0, which is one row of the key map below). The list row and this field would
  // otherwise disagree about the very instrument that was just selected.
  {
    std::string shown = instrument.name;
    if (bankCarriesNames() && !bankDeclaresInstrumentGroups()) {
      shown = displayedSampleName(bank_, bank_->articulationForProgram(instrument.program), shown);
    }
    name_->setText(QString::fromStdString(shown));
  }
  // THE SOURCE FOLLOWS THE SAME RULE AS THE NAME, for the same reason: a bank that carries its own sources
  // (FF6, Chrono Trigger) must not show FF7's catalogue source when FF4/FF5/FF7 show the definition's own
  // attribution. The bank's value wins while it has one, exactly as `displayedSampleName` wins for the name.
  {
    std::string shownSource = instrument.source;
    bool foundDefinition = false;
    if (bank_ != nullptr && !bank_->articulations.empty()) {
      const auto articulation = bank_->articulationForProgram(instrument.program);
      const auto byArticulation = definitionArticulationSources_.find(articulation);
      if (byArticulation != definitionArticulationSources_.end()) {
        shownSource = byArticulation->second;
        foundDefinition = true;
      }
    }
    if (!foundDefinition) {
      const auto byProgram = definitionSources_.find(instrument.program);
      if (byProgram != definitionSources_.end()) shownSource = byProgram->second;
    }
    if (!foundDefinition && bank_ != nullptr && !bank_->articulationSources.empty()) {
      const std::string bankSource =
          bank_->sourceForArticulation(bank_->articulationForProgram(instrument.program));
      if (!bankSource.empty()) shownSource = bankSource;
    }
    source_->setText(QString::fromStdString(shownSource));
    // A long attribution starts at the left: `setText` leaves the caret at the end, which scrolls the
    // interesting `VGM: <library>` prefix out of view in the narrow field.
    source_->setCursorPosition(0);
  }
  gmPatch_->setValue(instrument.generalMidiPatch);
  // A MELODIC ROW SHOWS THE PLACEHOLDER, not the model's -1: this spinbox is 0-based (`0` is its
  // "—"), so -1 would be clamped to 0 and read as "a kit piece was chosen".
  gmDrumNote_->setValue(instrument.kind == akseq::config::InstrumentKind::Drum
                            ? instrument.drumNote
                            : akseq::config::kDrumNoteAny);
  applyKindToWidgets(instrument.kind);
  loading_ = false;

  // THE EVIDENCE GOES WITH THE SWITCH IT IS EVIDENCE ABOUT. The observed drum use used to be a line in a
  // "Sample Details" block (docs/19 item 5 removes that block, because it repeated the Samples tab), but
  // the fact itself is not a duplicate of anything: it is whether the loaded songs switch a track to a kit
  // here. The switch's own tooltip is where a reader looks when asking "is this really a drum?" — and the
  // two catalog sentences say exactly what the relationship is (the label is the user's, the evidence is
  // shown and not applied).
  QString drumTip = QString::fromStdString(akseq::loc::tr("instrument.kind.set.drum"));
  if (instrument.observedDrumUse) {
    drumTip += QStringLiteral("  —  ") +
               QString::fromStdString(akseq::loc::tr("instrument.observed.drum")) +
               QStringLiteral("  ") + QString::fromStdString(akseq::loc::tr("instrument.disagree"));
  }
  kindDrum_->setToolTip(drumTip);

  // The envelope of this instrument's FIRST assigned sample, so selecting an instrument shows something
  // rather than an empty graph. An instrument with no assigned sample has no envelope to show, and the
  // pane says so instead of leaving the previous one standing — a curve left over from a different
  // selection would be read as this instrument's.
  const int firstSample = instrument.samples.empty() ? -1 : instrument.samples.front();
  showResolvedSample(firstSample);
  // Preserve tab 1's own selected sample once the user has chosen one; otherwise seed it with the
  // instrument's first sample.
  if (sampleView_ != nullptr && currentSampleId_ < 0) sampleView_->setSelectedSample(firstSample);
  // THE FF8/FF9 STANDARD FOLLOWS THE SELECTION, and this is the one place it is rebuilt from: the key map
  // is this instrument's own regions/records, and the destination table's column depends on its kind.
  // The rebuild happens now, after `loading_` is back false and the model is settled — never from inside a
  // cell's own edit, which would delete the QSpinBox that emitted it.
  rebuildKeyMapStrips();
  updateEnvelopePreview();
  refreshEnvelopeSection();
  refreshVibratoSection();
  refreshFmSection();
  updateSummary();
}

void InstrumentPanel::showResolvedSample(int sampleId) {
  // ONE PLACE where "the pane is now looking at this sample" happens, so the envelope, the waveform and the
  // keyboard's numbers can never disagree about which sound is on screen. The Win32 shell needed an explicit
  // note about this: the panel shows an INSTRUMENT while the sound belongs to a SAMPLE, and those are
  // different things by design.
  panelSample_ = sampleId;
  // THE PREVIEW FOLLOWS THE SAMPLE WHEN NO MAP ROW IS HIGHLIGHTED. A map row's own envelope wins while a
  // strip is selected (that is what the preview is for); with no map the articulation's own eight ADSR
  // bytes are what the pane can honestly show — the eight bytes are hardware and live in the BANK, not in
  // the model's Sample, so a sample id outside the bank clears the preview rather than drawing a default.
  updateEnvelopePreview();
  if (sampleView_ != nullptr) {
    // The MODEL's half of the metadata under the waveform: the GM patch and bank, which are documentation
    // rather than hardware. The pane composes the hardware cells itself.
    const akseq::config::Sample* sample = model_.sampleById(sampleId);
    sampleView_->setModelMetadata(sample == nullptr ? -1 : sample->generalMidiPatch,
                                  sample == nullptr ? -1 : sample->generalMidiBank);
    sampleView_->setArticulation(sampleId);
  }
  // The keys carry this sample's number, over the whole keyboard (docs/19 items 3 and 4).
  pushKeyboardAssignments();
}

void InstrumentPanel::showSample(int id) {
  const auto* sample = model_.sampleById(id);
  if (sample == nullptr) return;
  currentSampleId_ = id;

  loading_ = true;
  name_->setText(QString::fromStdString(displayedSampleName(
      bank_, static_cast<std::size_t>(sample->id < 0 ? 0 : sample->id), sample->name)));
  source_->setText(QString::fromStdString(sample->source));
  gmPatch_->setValue(sample->generalMidiPatch);
  // A kit piece is shown by its NOTE where the sample carries one, and by the placeholder otherwise.
  // The field is not part of a sample's edit path (the Samples tab has no Type switch), so this is a
  // READ of the file's own value rather than a control the user is invited to change here.
  gmDrumNote_->setValue(akseq::config::isGmDrumNote(sample->drumNote) ? sample->drumNote
                                                                    : akseq::config::kDrumNoteAny);
  gmDrumNote_->setEnabled(akseq::config::isGmDrumNote(sample->drumNote));
  loading_ = false;

  showResolvedSample(id);
  if (sampleView_ != nullptr) sampleView_->setSelectedSample(id);
  updateSummary();
}

akseq::config::InstrumentKind InstrumentPanel::kindFromWidgets() const {
  // The switch is exclusive, so one of the two answers is always available. Written as a single expression
  // so there is no third "neither" state to handle elsewhere.
  return kindDrum_ != nullptr && kindDrum_->isChecked() ? akseq::config::InstrumentKind::Drum
                                                        : akseq::config::InstrumentKind::Melodic;
}

void InstrumentPanel::applyKindToWidgets(akseq::config::InstrumentKind kind) {
  const bool drum = kind == akseq::config::InstrumentKind::Drum;
  if (kindDrum_ != nullptr) kindDrum_->setChecked(drum);
  if (kindMelodic_ != nullptr) kindMelodic_->setChecked(!drum);
  // THE KIT PIECE FIELD IS LIVE ONLY FOR A DRUM. A melodic instrument has no kit piece, and leaving
  // the control enabled would invite a number that the export would ignore -- a field that accepts an
  // edit and then does nothing is worse than a disabled one.
  if (gmDrumNote_ != nullptr) gmDrumNote_->setEnabled(drum);
  if (gmDrumNoteLabel_ != nullptr) gmDrumNoteLabel_->setEnabled(drum);
}

QString InstrumentPanel::instrumentTip(const akseq::config::Instrument& instrument) const {
  // A tooltip carries what the row has no space for: what it is assigned, and whether it is a drum. One
  // function, because BOTH the list build and a commit that changes the kind have to produce the same
  // sentence — two copies would drift and the tooltip would start disagreeing with the switch.
  QString tip;
  if (!instrument.samples.empty()) {
    QString ids;
    for (std::size_t i = 0; i < instrument.samples.size(); ++i) {
      if (i > 0) ids += QLatin1String(", ");
      ids += QString::number(instrument.samples[i]);
    }
    // A whole tooltip sentence with a hole in it, rather than `instrument.samples.count` glued to a
    // plural marker: that key is the bare noun HEADING ("samples"), and this line carries a count and
    // a list of ids. Reusing it would produce a heading where a sentence belongs.
    tip = QString::fromStdString(akseq::loc::tr(
        "instrument.tip.samples",
        {{"count", std::to_string(instrument.samples.size())}, {"ids", ids.toStdString()}}));
  } else {
    // SAID EXPLICITLY. An instrument with no assigned sample is a real state — a program may select
    // something nothing is assigned to — and a blank tooltip would read as "unknown" instead. The
    // catalog already has this sentence: `instrument.noassign`.
    tip = QString::fromStdString(akseq::loc::tr("instrument.noassign"));
  }
  if (instrument.kind == akseq::config::InstrumentKind::Drum) {
    // The same word the TYPE switch uses for this instrument (`instrument.kind.drum`), so the tooltip
    // and the label cannot call it two different things. The separator is punctuation.
    tip += QStringLiteral("  · ") + QString::fromStdString(akseq::loc::tr("instrument.kind.drum"));
  }
  return tip;
}

void InstrumentPanel::commitFields(FieldEdit field) {
  if (loading_) return;

  // THE VISIBLE SELECTION IS THE AUTHORITY. A queued row change can leave `instrumentRow_` one behind the
  // list the user is looking at; committing to the stale row is how a Source click renamed its neighbour.
  if (tab_ == 0 && list_ != nullptr && list_->currentRow() >= 0 &&
      list_->currentRow() != instrumentRow_) {
    instrumentRow_ = list_->currentRow();
  }

  bool changed = false;
  if (tab_ == 0) {
    // Indexed by ROW, not by program number. The list is built from `model_.instruments` in order and
    // `modelFromBank` creates a record for every program (0..127), so row == index; going through
    // `instrumentForProgram` would look up by program number and be a different thing that happens to
    // agree, which is the kind of coincidence that breaks the moment a program is missing.
    if (instrumentRow_ < 0 || instrumentRow_ >= static_cast<int>(model_.instruments.size())) return;
    auto& instrument = model_.instruments[static_cast<std::size_t>(instrumentRow_)];
    // ONLY THE FIELD THAT FINISHED EDITING IS READ FROM ITS WIDGET. The other fields stay at the model's
    // values, so clicking Source cannot re-commit a stale Name (or a stale GM number) onto this row.
    const bool fromAll = field == FieldEdit::All;
    const std::string newName =
        fromAll || field == FieldEdit::Name ? name_->text().toStdString() : instrument.name;
    const std::string newSource =
        fromAll || field == FieldEdit::Source ? source_->text().toStdString() : instrument.source;
    const int newPatch =
        fromAll || field == FieldEdit::Patch ? gmPatch_->value() : instrument.generalMidiPatch;
    // 0 IS THE CONTROL'S "—" AND THE MODEL'S kDrumNoteAny, so it maps straight through; a melodic row
    // commits -1 instead, because it has no kit piece and "unassigned" is the honest value for one.
    const int newDrumNote =
        fromAll || field == FieldEdit::DrumNote ? gmDrumNote_->value() : instrument.drumNote;
    // THE TYPE SWITCH COMMITS THROUGH HERE TOO, so a click on it and an Enter in a text field cannot leave
    // the model and the widgets describing different states. A per-field edit does not touch the kind.
    const auto newKind = fromAll ? kindFromWidgets() : instrument.kind;
    const int drumNote = newKind == akseq::config::InstrumentKind::Drum
                             ? newDrumNote
                             : akseq::config::kDrumNoteUnassigned;
    changed = instrument.name != newName || instrument.source != newSource ||
              instrument.generalMidiPatch != newPatch || instrument.kind != newKind ||
              instrument.drumNote != drumNote;
    if (!changed) return;
    // THE KIND CHANGE REBUILDS THE STANDARD SECTIONS: they are two different maps (regions vs records)
    // and two different columns of the driver's destination table, so patching them in place would leave
    // a melodic table describing a drum instrument. Only a kind change forces the rebuild; a name edit
    // must not delete the map cell the user was just typing in.
    const bool kindChanged = instrument.kind != newKind;
    instrument.name = newName;
    instrument.source = newSource;
    instrument.generalMidiPatch = newPatch;
    instrument.drumNote = drumNote;
    instrument.kind = newKind;

    // The list label and tooltip have to follow the edit, or the row would keep the old name while the field
    // shows the new one — the two would disagree and only one of them would be the model. The prefix is
    // the instrument's PROGRAM, which is what `rebuildList` wrote: a caller-built model's row is not
    // necessarily its program number, so using the row here would change the label on every commit.
    if (auto* item = list_->item(instrumentRow_)) {
      item->setText(QStringLiteral("%1  %2")
                        .arg(instrument.program, 3, 10, QLatin1Char('0'))
                        .arg(QString::fromStdString(instrument.name)));
      item->setToolTip(instrumentTip(instrument));
    }
    if (kindChanged) {
      // A KIND CHANGE REPLACES THE MAP'S SHAPE (regions vs drum records), so the strips and keyboard
      // assignments are rebuilt — and the preview, which may now be following no row at all, is refreshed
      // with them.
      pushKeyboardAssignments();
      rebuildKeyMapStrips();
      updateEnvelopePreview();
    }
  } else {
    // BY ID, not by row. The sample list lives in the sample view's left column now (docs/19 item 4), so
    // "the row you clicked" is no longer this panel's to read — and the old code passed a list ROW to
    // `sampleById`, which agreed with the id only while the two happened to be in the same order.
    auto* sample = model_.sampleById(currentSampleId_);
    if (sample == nullptr) return;
    // Same rule as the instrument branch: only the field that finished editing is taken from its widget.
    const bool fromAll = field == FieldEdit::All;
    const std::string newName =
        fromAll || field == FieldEdit::Name ? name_->text().toStdString() : sample->name;
    const std::string newSource =
        fromAll || field == FieldEdit::Source ? source_->text().toStdString() : sample->source;
    const int newPatch =
        fromAll || field == FieldEdit::Patch ? gmPatch_->value() : sample->generalMidiPatch;
    changed = sample->name != newName || sample->source != newSource ||
              sample->generalMidiPatch != newPatch;
    if (!changed) return;
    sample->name = newName;
    sample->source = newSource;
    sample->generalMidiPatch = newPatch;
    // A SAMPLE HAS NO KIND SWITCH, and this field belongs to the INSTRUMENT tab's selection -- so
    // the sample's own state decides, not the widget: a sample whose patch is the drum marker (or a
    // real percussion note migrated out of it) keeps whatever note it carries, and anything else has
    // no kit piece to name.
    const bool sampleIsKitPiece =
        sample->generalMidiPatch == 128 || akseq::config::isGmDrumNote(sample->generalMidiPatch);
    if (!sampleIsKitPiece) sample->drumNote = akseq::config::kDrumNoteUnassigned;
    // The row that shows this name is in another pane, so the list is rebuilt FROM THE MODEL rather than
    // patched here: one source of truth, and the pane's own selection is restored by `pushSampleList`.
    pushSampleList();
  }

  if (!changed) return;
  dirty_ = true;

  updateSummary();
  emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.status.changed")));
}

QString InstrumentPanel::envelopeSummary() const {
  // THE PREVIEW REPLACED THE OLD ENVELOPE PANE, and this readback keeps its job: the curve has to be the
  // REAL level generator stepped sample by sample, not a placeholder, so the point count is reported next
  // to the fields it was built from. `row`/`mapRows` say which strip the preview is following (-1 = no row,
  // the articulation's own envelope), and the four numbers are the composed fields the strip edited.
  if (envelopePreview_ == nullptr) return QStringLiteral("(no envelope preview)");
  const akseq::config::Instrument* instrument = selectedInstrument();
  const int mapRows = instrument == nullptr
                          ? 0
                          : currentKind() == akseq::config::InstrumentKind::Drum
                                ? static_cast<int>(instrument->drumRecords.size())
                                : static_cast<int>(instrument->regions.size());
  const auto fields = previewFields();
  return QStringLiteral(
             "points=%1 hasCurve=%2 row=%3 mapRows=%4 attack=%5 sustainRate=%6 sustainMode=%7 "
             "release=%8 previewY=%9")
      .arg(envelopePreview_->pointCount())
      .arg(envelopePreview_->hasCurve() ? 1 : 0)
      .arg(mapSelectedRow_)
      .arg(mapRows)
      .arg(fields[0])
      .arg(fields[3])
      .arg(fields[6])
      .arg(fields[4])
      .arg(envelopePreview_->y());
}

void InstrumentPanel::setSoundingFromSequence(const akseq::codec::akao::Sequence* seq, int track,
                                             std::int32_t tick) {
  if (keyboard_ == nullptr) return;
  if (seq == nullptr || track < 0 || track >= static_cast<int>(seq->tracks.size())) {
    keyboard_->setSoundingKeys({});
    soundingKeyCount_ = 0;
    return;
  }

  // Read from the MODEL. A note sounds over [tick, tick + duration), which is the same interval the
  // player schedules and the same one the notation draws — so the keyboard cannot show a key lit that the
  // notation shows silent.
  std::set<int> keys;
  for (const auto& e : seq->tracks[static_cast<std::size_t>(track)].events) {
    if (e.category != akseq::codec::akao::Category::Note) continue;
    if (e.key < 0) continue;
    const std::int32_t start = e.tick;
    const std::int32_t end = e.tick + std::max<std::int32_t>(e.duration, 1);
    if (tick >= start && tick < end) keys.insert(e.key);
  }
  soundingKeyCount_ = static_cast<int>(keys.size());
  keyboard_->setSoundingKeys(keys);
}

int InstrumentPanel::soundingKeyCount() const { return soundingKeyCount_; }

void InstrumentPanel::setShowVelocityMeter(bool show) {
  if (keyboard_ != nullptr) keyboard_->setShowVelocityMeter(show);
}

bool InstrumentPanel::showVelocityMeter() const {
  return keyboard_ != nullptr && keyboard_->showVelocityMeter();
}

void InstrumentPanel::auditionKeyPressForCheck(int key, int velocity) {
  if (keyboard_ != nullptr) keyboard_->auditionKeyPressForCheck(key, velocity);
}

void InstrumentPanel::auditionKeyReleaseForCheck(int key) {
  if (keyboard_ != nullptr) keyboard_->auditionKeyReleaseForCheck(key);
}

QString InstrumentPanel::sampleViewSummary() const {
  if (sampleView_ == nullptr) return QStringLiteral("(no sample view)");
  // The decode's own numbers first — they are what prove the waveform is of the right bytes. Then the SHAPE
  // docs/19 item 4 asks for, measured: the list is this pane's left column and the waveform beside it is a
  // third of the width the old one had.
  return QStringLiteral(
             "art=%1 samples=%2 hasWaveform=%3 loop=%4..%5 repeat=%6 addr=0x%7..0x%8"
             "  listRows=%9 listW=%10 listH=%11 waveW=%12 waveH=%13 selected=%14 paneY=%15%16"
             "  %17")
      .arg(sampleView_->articulationId())
      .arg(sampleView_->sampleCount())
      .arg(sampleView_->hasWaveform() ? 1 : 0)
      .arg(sampleView_->loopStart())
      .arg(sampleView_->loopEnd())
      .arg(sampleView_->loopRepeats() ? 1 : 0)
      .arg(sampleView_->sampleStartAddr(), 0, 16)
      .arg(sampleView_->sampleEndAddr(), 0, 16)
      .arg(sampleView_->listCount())
      .arg(sampleView_->listWidth())
      .arg(sampleView_->listHeight())
      .arg(sampleView_->waveWidth())
      .arg(sampleView_->waveHeight())
      .arg(sampleView_->selectedSample())
      .arg(sampleView_->y())
             .arg(sampleView_->emptyReason().isEmpty()
                      ? QString()
                      : QStringLiteral("  reason: %1").arg(sampleView_->emptyReason()))
             .arg(sampleView_->usedSampleSummary());
}

QString InstrumentPanel::keyboardSummary() const {
  if (keyboard_ == nullptr) return QStringLiteral("(no keyboard)");
  // Hit-test the centre of the first black key in range and report what it resolved to. Drawing and
  // hit-testing share the layout arrays, but this is the assertion that they AGREE — and a black key is
  // the case where the two would disagree if the white test ran first.
  int blackKey = -1;
  QRect blackRect;
  for (int key = KeyboardPane::kFirstKey; key < KeyboardPane::kFirstKey + KeyboardPane::kKeyCount;
       ++key) {
    const QRect r = keyboard_->keyRect(key);
    // A black key is shorter than a white one, which is what identifies it geometrically.
    if (!r.isValid()) continue;
    if (r.height() < keyboard_->keyRect(60).height()) {
      blackKey = key;
      blackRect = r;
      break;
    }
  }
  if (blackKey < 0) return QStringLiteral("keys laid out: no black key found (FAIL)");

  const QPoint centre = blackRect.center();
  const int resolved = keyboard_->keyAt(centre);
  // The white-key width is the number that says whether this keyboard is USABLE — 88 keys at under about
  // 6 px each is a texture rather than an instrument, and reporting it is how that gets noticed instead
  // of shipped. Counted rather than assumed: the 88-key range has 52 white keys, not 88 * 7/12.
  int whiteKeys = 0;
  for (int key = KeyboardPane::kFirstKey; key < KeyboardPane::kFirstKey + KeyboardPane::kKeyCount;
       ++key) {
    const int pitchClass = key % 12;
    if (pitchClass != 1 && pitchClass != 3 && pitchClass != 6 && pitchClass != 8 && pitchClass != 10) {
      ++whiteKeys;
    }
  }

  // THE BLACK KEY IS SHORT: the two heights and their ratio, from the array the painting AND the hit test
  // both read. docs/19 item 3 puts a black key at the upper 60-65% of the white key, so this pair is the
  // evidence for the fix — and a black key that reached the bottom would show up here as 1.00 while every
  // other number in this line still looked right.
  const int whiteH = keyboard_->whiteKeyHeight();
  const int blackH = keyboard_->blackKeyHeight();
  const double ratio = whiteH > 0 ? static_cast<double>(blackH) / whiteH : 0.0;

  // THE VELOCITY RULE, SAMPLED THROUGH THE KEY. "A press deeper into the key gives a HIGHER velocity"
  // (docs/19 item 3) is a claim about a monotone mapping, so it is walked rather than asserted: nine depths
  // from the top of the key to the bottom, and the sequence must never go down.
  const QRect probe = keyboard_->keyRect(60);
  int vTop = 0;
  int vBottom = 0;
  bool monotone = probe.isValid();
  if (probe.isValid()) {
    int previous = -1;
    for (int i = 0; i <= 8; ++i) {
      const int y = probe.top() + (probe.height() - 1) * i / 8;
      const int v = keyboard_->velocityAtY(60, y);
      if (i == 0) vTop = v;
      if (i == 8) vBottom = v;
      if (v < previous) monotone = false;
      previous = v;
    }
  }

  // WHICH SAMPLE SERVES WHICH KEYS. One range covering the whole keyboard is the FF7 model (docs/19 item 4),
  // and the COUNT OF NUMBERED KEYS is the honest measure of "the keys show the sample number": a black key is
  // ~11px wide here and cannot hold "#12", so it is reported as the white/black split rather than assumed.
  const std::vector<KeyboardPane::KeyAssignment>& ranges = keyboard_->keyAssignments();
  QString span;
  if (!ranges.empty()) {
    span = QStringLiteral("%1..%2:#%3")
               .arg(ranges.front().firstKey)
               .arg(ranges.front().lastKey)
               .arg(ranges.front().sampleId);
  } else {
    span = QStringLiteral("none");
  }

  return QStringLiteral(
             "firstBlackKey=%1 hitTest=%2 %3  litKeys=%4 paneWidth=%5 whiteKeyPx=%6"
             "  whiteKeyH=%7 blackKeyH=%8 ratio=%9 whiteKeys=%10"
             "  whiteKeyW=%11 numberedKeys=%12/%13 white=%14 black=%15 fullForm=%16 compactForm=%17"
             "  ranges=%18 assign=%19 blackKeyW=%20 blackNeedW=%21"
             "  velocityTop=%22 velocityBottom=%23 monotone=%24 paneY=%25"
             // THE 2026-10-18 KEYBOARD WORK, READ BACK: the sample colours painted (one per key whose band
             // has room) and the measured distance from the first numbered white key's ink to the key's
             // bottom. A bottom-aligned number has a small positive gap; the old centred number's gap was
             // about half the key height, so this number is the difference between the two layouts.
             "  sampleColours=%26 numbersBottomGap=%27")
      .arg(blackKey)
      .arg(resolved)
      .arg(resolved == blackKey ? QStringLiteral("PASS: black key wins")
                                : QStringLiteral("FAIL: a white key underneath won"))
      .arg(soundingKeyCount_)
      .arg(keyboard_->width())
      .arg(whiteKeys > 0 ? static_cast<double>(keyboard_->width()) / whiteKeys : 0.0, 0, 'f', 1)
      .arg(whiteH)
      .arg(blackH)
      .arg(ratio, 0, 'f', 3)
      .arg(whiteKeys)
      .arg(keyboard_->whiteKeyWidth())
      .arg(keyboard_->numberedKeyCount())
      .arg(KeyboardPane::kKeyCount)
      .arg(keyboard_->numberedWhiteCount())
      .arg(keyboard_->numberedBlackCount())
      .arg(keyboard_->numberedCatalogFormCount())
      .arg(keyboard_->numberedCompactFormCount())
      .arg(ranges.size())
      .arg(span)
      .arg(keyboard_->blackKeyMaxWidth())
      .arg(keyboard_->blackLabelNeedWidth())
      .arg(vTop)
      .arg(vBottom)
      .arg(monotone ? QStringLiteral("PASS: deeper is higher") : QStringLiteral("FAIL: not monotone"))
      .arg(keyboard_->y())
      .arg(keyboard_->sampleColouredKeyCount())
      .arg(keyboard_->numberBottomGap());
}

// =====================================================================================================
// THE FF8/FF9 INSTRUMENT STANDARD, part 1: the KEY MAP (docs/79 sections 79.2-79.4)
// =====================================================================================================

akseq::config::InstrumentKind InstrumentPanel::currentKind() const {
  const akseq::config::Instrument* instrument = selectedInstrument();
  return instrument == nullptr ? akseq::config::InstrumentKind::Melodic : instrument->kind;
}

akseq::config::InstrumentKind InstrumentPanel::currentKindForCheck() const { return currentKind(); }

const akseq::config::Instrument* InstrumentPanel::selectedInstrument() const {
  if (instrumentRow_ >= 0 && instrumentRow_ < static_cast<int>(model_.instruments.size())) {
    return &model_.instruments[static_cast<std::size_t>(instrumentRow_)];
  }
  return nullptr;
}

akseq::config::Instrument* InstrumentPanel::selectedInstrumentMutable() {
  if (instrumentRow_ >= 0 && instrumentRow_ < static_cast<int>(model_.instruments.size())) {
    return &model_.instruments[static_cast<std::size_t>(instrumentRow_)];
  }
  return nullptr;
}

// =============================================================================================
// THE TRACKER INSTRUMENT: ENVELOPES AND INITIAL FILTER (docs/221)
// =============================================================================================

void InstrumentPanel::buildEnvelopeSection(QWidget* details) {
  envelopeSection_ = new QWidget(details);
  auto* column = new QVBoxLayout(envelopeSection_);
  column->setContentsMargins(metrics::kPad, metrics::kPadSmall, metrics::kPad, metrics::kPad);
  column->setSpacing(metrics::kPadSmall);

  auto* headerRow = new QHBoxLayout();
  headerRow->setContentsMargins(0, 0, 0, 0);
  headerRow->setSpacing(metrics::kPadSmall);
  trackerEnvelopeHeading_ = new QLabel(envelopeSection_);
  trackerEnvelopeHeading_->setObjectName(QStringLiteral("panelHeader"));
  trackerEnvelopeHeading_->setText(
      QString::fromStdString(akseq::loc::tr("instrument.envelope.heading")));
  headerRow->addWidget(trackerEnvelopeHeading_, 0, Qt::AlignVCenter);

  const auto makeTypeButton = [this](const char* textKey, int kind) {
    auto* button = new QToolButton(envelopeSection_);
    button->setText(QString::fromStdString(akseq::loc::tr(textKey)));
    button->setCheckable(true);
    button->setChecked(kind == 0);
    button->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.envelope.type.tip")));
    connect(button, &QToolButton::clicked, this, [this, kind] {
      trackerEnvelopeKind_ = kind;
      refreshEnvelopeSection();
    });
    return button;
  };
  trackerVolumeButton_ = makeTypeButton("instrument.envelope.volume", 0);
  trackerPanButton_ = makeTypeButton("instrument.envelope.pan", 1);
  trackerPitchButton_ = makeTypeButton("instrument.envelope.pitch", 2);
  headerRow->addSpacing(metrics::kPad);
  headerRow->addWidget(trackerVolumeButton_, 0, Qt::AlignVCenter);
  headerRow->addWidget(trackerPanButton_, 0, Qt::AlignVCenter);
  headerRow->addWidget(trackerPitchButton_, 0, Qt::AlignVCenter);
  headerRow->addStretch(1);

  const auto makeToggle = [this](const char* textKey) {
    auto* button = new QToolButton(envelopeSection_);
    button->setText(QString::fromStdString(akseq::loc::tr(textKey)));
    button->setCheckable(true);
    return button;
  };
  trackerCutoffModeButton_ = makeToggle("instrument.envelope.cutoffMode");
  trackerCutoffModeButton_->setToolTip(
      QString::fromStdString(akseq::loc::tr("instrument.envelope.cutoffMode.tip")));
  trackerEnabledButton_ = makeToggle("instrument.envelope.enabled");
  trackerLoopButton_ = makeToggle("instrument.envelope.loop");
  trackerSustainButton_ = makeToggle("instrument.envelope.sustain");
  headerRow->addWidget(trackerCutoffModeButton_, 0, Qt::AlignVCenter);
  headerRow->addWidget(trackerEnabledButton_, 0, Qt::AlignVCenter);
  headerRow->addWidget(trackerLoopButton_, 0, Qt::AlignVCenter);
  headerRow->addWidget(trackerSustainButton_, 0, Qt::AlignVCenter);
  column->addLayout(headerRow);

  trackerCurve_ = new InstrumentEnvelopeCurve(theme_, envelopeSection_);
  column->addWidget(trackerCurve_);
  connect(trackerCurve_, &InstrumentEnvelopeCurve::pointAdded, this,
          &InstrumentPanel::onEnvelopePointAdded);
  connect(trackerCurve_, &InstrumentEnvelopeCurve::pointMoved, this,
          &InstrumentPanel::onEnvelopePointMoved);
  connect(trackerCurve_, &InstrumentEnvelopeCurve::pointRemoved, this,
          &InstrumentPanel::onEnvelopePointRemoved);

  trackerEnvelopeHint_ = new QLabel(envelopeSection_);
  trackerEnvelopeHint_->setObjectName(QStringLiteral("previewCaption"));
  trackerEnvelopeHint_->setWordWrap(true);
  trackerEnvelopeHint_->setText(QString::fromStdString(akseq::loc::tr("instrument.envelope.hint")));
  column->addWidget(trackerEnvelopeHint_);

  // NEW NOTE ACTION (IT only, like the rest of this section). The instrument header's NNA decides what a
  // new note does to the one already sounding; DCT/DCA are its duplicate-check pair. The writer restores
  // them and the importer uses the module's own values, so this is the editable form of the file's bytes.
  auto* nnaRow = new QHBoxLayout();
  nnaRow->setContentsMargins(0, metrics::kPadSmall, 0, 0);
  nnaRow->setSpacing(metrics::kPadSmall);
  trackerNnaHeading_ = new QLabel(envelopeSection_);
  trackerNnaHeading_->setObjectName(QStringLiteral("panelHeader"));
  trackerNnaHeading_->setText(QString::fromStdString(akseq::loc::tr("instrument.nna.heading")));
  nnaRow->addWidget(trackerNnaHeading_, 0, Qt::AlignVCenter);
  const auto makeLabel = [this](const char* key) {
    auto* label = new QLabel(QString::fromStdString(akseq::loc::tr(key)), envelopeSection_);
    label->setObjectName(QStringLiteral("formLabel"));
    return label;
  };
  trackerNnaCombo_ = new QComboBox(envelopeSection_);
  trackerNnaCombo_->setMinimumWidth(110);
  trackerNnaCombo_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.nna.tip")));
  for (int i = 0; i < 4; ++i) trackerNnaCombo_->addItem(QString(), i);
  trackerDctCombo_ = new QComboBox(envelopeSection_);
  trackerDctCombo_->setMinimumWidth(100);
  trackerDctCombo_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.dct.tip")));
  for (int i = 0; i < 4; ++i) trackerDctCombo_->addItem(QString(), i);
  trackerDcaCombo_ = new QComboBox(envelopeSection_);
  trackerDcaCombo_->setMinimumWidth(100);
  trackerDcaCombo_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.dca.tip")));
  for (int i = 0; i < 3; ++i) trackerDcaCombo_->addItem(QString(), i);
  nnaRow->addSpacing(metrics::kPad);
  nnaRow->addWidget(makeLabel("instrument.nna.label"), 0, Qt::AlignVCenter);
  nnaRow->addWidget(trackerNnaCombo_, 0, Qt::AlignVCenter);
  nnaRow->addSpacing(metrics::kPad);
  nnaRow->addWidget(makeLabel("instrument.dct.label"), 0, Qt::AlignVCenter);
  nnaRow->addWidget(trackerDctCombo_, 0, Qt::AlignVCenter);
  nnaRow->addSpacing(metrics::kPad);
  nnaRow->addWidget(makeLabel("instrument.dca.label"), 0, Qt::AlignVCenter);
  nnaRow->addWidget(trackerDcaCombo_, 0, Qt::AlignVCenter);
  nnaRow->addStretch(1);
  column->addLayout(nnaRow);
  trackerNnaHint_ = new QLabel(envelopeSection_);
  trackerNnaHint_->setObjectName(QStringLiteral("previewCaption"));
  trackerNnaHint_->setWordWrap(true);
  trackerNnaHint_->setText(QString::fromStdString(akseq::loc::tr("instrument.nna.hint")));
  column->addWidget(trackerNnaHint_);
  retranslateNnaCombos();
  connect(trackerNnaCombo_, &QComboBox::currentIndexChanged, this, [this](int) { markNnaEdited(); });
  connect(trackerDctCombo_, &QComboBox::currentIndexChanged, this, [this](int) { markNnaEdited(); });
  connect(trackerDcaCombo_, &QComboBox::currentIndexChanged, this, [this](int) { markNnaEdited(); });

  // THE INITIAL FILTER (IFC/IFR): two values and the file's own "use this value" bit per value.
  auto* filterRow = new QHBoxLayout();
  filterRow->setContentsMargins(0, metrics::kPadSmall, 0, 0);
  filterRow->setSpacing(metrics::kPadSmall);
  trackerFilterHeading_ = new QLabel(envelopeSection_);
  trackerFilterHeading_->setObjectName(QStringLiteral("panelHeader"));
  trackerFilterHeading_->setText(
      QString::fromStdString(akseq::loc::tr("instrument.filter.heading")));
  filterRow->addWidget(trackerFilterHeading_, 0, Qt::AlignVCenter);
  trackerCutoffField_ = new ValueSpin(theme_, envelopeSection_);
  trackerCutoffField_->configure(0, 127, 127, -1);
  trackerResonanceField_ = new ValueSpin(theme_, envelopeSection_);
  trackerResonanceField_->configure(0, 127, 0, -1);
  trackerCutoffUseButton_ = new QToolButton(envelopeSection_);
  trackerCutoffUseButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.filter.use")));
  trackerCutoffUseButton_->setCheckable(true);
  trackerResonanceUseButton_ = new QToolButton(envelopeSection_);
  trackerResonanceUseButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.filter.use")));
  trackerResonanceUseButton_->setCheckable(true);
  filterRow->addWidget(trackerCutoffUseButton_, 0, Qt::AlignVCenter);
  filterRow->addWidget(trackerCutoffField_, 0, Qt::AlignVCenter);
  filterRow->addSpacing(metrics::kPad);
  filterRow->addWidget(trackerResonanceUseButton_, 0, Qt::AlignVCenter);
  filterRow->addWidget(trackerResonanceField_, 0, Qt::AlignVCenter);
  filterRow->addStretch(1);
  column->addLayout(filterRow);
  trackerFilterHint_ = new QLabel(envelopeSection_);
  trackerFilterHint_->setObjectName(QStringLiteral("previewCaption"));
  trackerFilterHint_->setWordWrap(true);
  trackerFilterHint_->setText(QString::fromStdString(akseq::loc::tr("instrument.filter.hint")));
  column->addWidget(trackerFilterHint_);

  const auto envelopeEdited = [this] { markEnvelopeEdited(); };
  connect(trackerEnabledButton_, &QToolButton::clicked, this, envelopeEdited);
  connect(trackerLoopButton_, &QToolButton::clicked, this, envelopeEdited);
  connect(trackerSustainButton_, &QToolButton::clicked, this, envelopeEdited);
  connect(trackerCutoffModeButton_, &QToolButton::clicked, this, envelopeEdited);
  connect(trackerCutoffField_, &QLineEdit::editingFinished, this, envelopeEdited);
  connect(trackerResonanceField_, &QLineEdit::editingFinished, this, envelopeEdited);
  connect(trackerCutoffUseButton_, &QToolButton::clicked, this, envelopeEdited);
  connect(trackerResonanceUseButton_, &QToolButton::clicked, this, envelopeEdited);

  if (auto* layout = qobject_cast<QVBoxLayout*>(details->layout())) layout->addWidget(envelopeSection_);
}

void InstrumentPanel::buildFmSection(QWidget* details) {
  fmSection_ = new QWidget(details);
  auto* grid = new QGridLayout(fmSection_);
  grid->setContentsMargins(0, metrics::kPadSmall, 0, metrics::kPadSmall);
  grid->setHorizontalSpacing(6);
  grid->setVerticalSpacing(3);
  auto* heading = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.fm.title")), fmSection_);
  heading->setObjectName(QStringLiteral("panelHeader"));
  grid->addWidget(heading, 0, 0, 1, 12);
  auto* fmImport = new QToolButton(fmSection_);
  fmImport->setText(QString::fromStdString(akseq::loc::tr("instrument.fm.import")));
  fmImport->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.fm.import.hint")));
  auto* fmExport = new QToolButton(fmSection_);
  fmExport->setText(QString::fromStdString(akseq::loc::tr("instrument.fm.export")));
  fmExport->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.fm.export.hint")));
  auto* fmConvert = new QToolButton(fmSection_);
  fmConvert->setText(QString::fromStdString(akseq::loc::tr("instrument.fm.convertToSamples")));
  fmConvert->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.fm.convertToSamples.hint")));
  connect(fmConvert, &QToolButton::clicked, this, &InstrumentPanel::fmToSamplesRequested);
  grid->addWidget(fmConvert, 0, 8, 1, 2);
  grid->addWidget(fmImport, 0, 10, 1, 1);
  grid->addWidget(fmExport, 0, 11, 1, 1);
  connect(fmImport, &QToolButton::clicked, this, [this]() {
    akseq::config::Instrument* instrument = selectedInstrumentMutable();
    if (instrument == nullptr) return;
    const QString path = QFileDialog::getOpenFileName(
        this, QString::fromStdString(akseq::loc::tr("instrument.fm.import")), QString(),
        QStringLiteral("TFI FM instrument (*.tfi)"));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
      emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.fm.import.failed")));
      return;
    }
    const QByteArray bytes = file.readAll();
    std::vector<std::uint8_t> raw(bytes.begin(), bytes.end());
    std::string error;
    auto patch = akseq::codec::genesis::parseTfi(raw, &error);
    if (!patch.has_value()) {
      emit statusMessage(QStringLiteral("TFI: %1").arg(QString::fromStdString(error)));
      return;
    }
    instrument->fmPatch = *patch;
    instrument->hasFm = true;
    dirty_ = true;
    refreshFmSection();
    updateSummary();
    emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.status.changed")));
  });
  connect(fmExport, &QToolButton::clicked, this, [this]() {
    akseq::config::Instrument* instrument = selectedInstrumentMutable();
    if (instrument == nullptr) return;
    QString suggestion = QString::fromStdString(instrument->name);
    if (suggestion.trimmed().isEmpty()) suggestion = QStringLiteral("instrument");
    suggestion.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    const QString path = QFileDialog::getSaveFileName(
        this, QString::fromStdString(akseq::loc::tr("instrument.fm.export")),
        suggestion + QStringLiteral(".tfi"), QStringLiteral("TFI FM instrument (*.tfi)"));
    if (path.isEmpty()) return;
    QString finalPath = path;
    if (!finalPath.endsWith(QStringLiteral(".tfi"), Qt::CaseInsensitive)) finalPath += QStringLiteral(".tfi");
    QFile file(finalPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.fm.export.failed")));
      return;
    }
    const auto bytes = akseq::codec::genesis::writeTfi(instrument->hasFm
                                                           ? instrument->fmPatch
                                                           : instrument->fmPatch);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size()));
    file.close();
  });

  static const char* const kGlobalKeys[6] = {
      "instrument.fm.algorithm", "instrument.fm.feedback", "instrument.fm.lfo_enable",
      "instrument.fm.lfo_rate", "instrument.fm.ams", "instrument.fm.pms"};
  for (int i = 0; i < 6; ++i) {
    auto* label = new QLabel(QString::fromStdString(akseq::loc::tr(kGlobalKeys[i])), fmSection_);
    grid->addWidget(label, 1, i * 2);
    auto* field = new ValueSpin(theme_, fmSection_);
    field->configure(kFmGlobalMin[i], kFmGlobalMax[i], kFmGlobalMin[i], -1);
    field->setMinimumWidth(52);
    field->setChanged([this, i](int value) { onFmFieldEdited(-1, i, value); });
    fmGlobalFields_[static_cast<std::size_t>(i)] = field;
    grid->addWidget(field, 1, i * 2 + 1);
  }

  static const char* const kOperatorKeys[11] = {
      "instrument.fm.op.mul", "instrument.fm.op.dt", "instrument.fm.op.tl", "instrument.fm.op.rs",
      "instrument.fm.op.ar", "instrument.fm.op.am", "instrument.fm.op.dr", "instrument.fm.op.sr",
      "instrument.fm.op.sl", "instrument.fm.op.rr", "instrument.fm.op.ssg"};
  grid->addWidget(new QLabel(QStringLiteral("OP"), fmSection_), 2, 0);
  for (int fieldIndex = 0; fieldIndex < 11; ++fieldIndex) {
    auto* label = new QLabel(QString::fromStdString(akseq::loc::tr(kOperatorKeys[fieldIndex])), fmSection_);
    label->setAlignment(Qt::AlignCenter);
    grid->addWidget(label, 2, fieldIndex + 1);
  }
  for (int op = 0; op < 4; ++op) {
    auto* opLabel = new QLabel(QStringLiteral("OP %1").arg(op + 1), fmSection_);
    grid->addWidget(opLabel, 3 + op, 0);
    for (int fieldIndex = 0; fieldIndex < 11; ++fieldIndex) {
      auto* field = new ValueSpin(theme_, fmSection_);
      field->configure(kFmOperatorMin[fieldIndex], kFmOperatorMax[fieldIndex], kFmOperatorMin[fieldIndex], -1);
      field->setMinimumWidth(52);
      field->setChanged([this, op, fieldIndex](int value) { onFmFieldEdited(op, fieldIndex, value); });
      fmOperatorFields_[static_cast<std::size_t>(op * 11 + fieldIndex)] = field;
      grid->addWidget(field, 3 + op, fieldIndex + 1);
    }
  }
  grid->setColumnStretch(12, 1);
  fmSection_->setVisible(false);
  if (auto* layout = qobject_cast<QVBoxLayout*>(details->layout())) layout->addWidget(fmSection_);
}

void InstrumentPanel::refreshFmSection() {
  if (fmSection_ == nullptr) return;
  const akseq::config::Instrument* instrument = selectedInstrument();
  const QString driver = runningDriverId();
  const bool genesisTarget =
      driver == QStringLiteral("genesis") || driver == QStringLiteral("segacd") ||
      driver == QStringLiteral("genesis32x") || driver == QStringLiteral("segacd32x");
  const bool show = instrument != nullptr && (instrument->hasFm || genesisTarget);
  fmSection_->setVisible(show);
  if (!show) return;
  const bool wasLoading = loading_;
  loading_ = true;
  const akseq::config::FmPatch& patch = instrument->fmPatch;
  fmGlobalFields_[0]->setValue(patch.algorithm);
  fmGlobalFields_[1]->setValue(patch.feedback);
  fmGlobalFields_[2]->setValue(patch.lfoEnabled ? 1 : 0);
  fmGlobalFields_[3]->setValue(patch.lfoRate);
  fmGlobalFields_[4]->setValue(patch.ams);
  fmGlobalFields_[5]->setValue(patch.pms);
  for (int op = 0; op < 4; ++op) {
    const akseq::config::FmOperator& value = patch.operators[static_cast<std::size_t>(op)];
    auto* fields = &fmOperatorFields_[static_cast<std::size_t>(op * 11)];
    fields[0]->setValue(value.mul);
    fields[1]->setValue(value.detune);
    fields[2]->setValue(value.totalLevel);
    fields[3]->setValue(value.rateScaling);
    fields[4]->setValue(value.attackRate);
    fields[5]->setValue(value.amplitudeModulation ? 1 : 0);
    fields[6]->setValue(value.decayRate);
    fields[7]->setValue(value.sustainRate);
    fields[8]->setValue(value.sustainLevel);
    fields[9]->setValue(value.releaseRate);
    fields[10]->setValue(value.ssgEg);
  }
  loading_ = wasLoading;
}

void InstrumentPanel::onFmFieldEdited(int operatorIndex, int fieldIndex, int value) {
  if (loading_) return;
  akseq::config::Instrument* instrument = selectedInstrumentMutable();
  if (instrument == nullptr) return;
  config::FmPatch& patch = instrument->fmPatch;
  if (operatorIndex < 0) {
    switch (fieldIndex) {
      case 0: patch.algorithm = static_cast<std::uint8_t>(value); break;
      case 1: patch.feedback = static_cast<std::uint8_t>(value); break;
      case 2: patch.lfoEnabled = value != 0; break;
      case 3: patch.lfoRate = static_cast<std::uint8_t>(value); break;
      case 4: patch.ams = static_cast<std::uint8_t>(value); break;
      case 5: patch.pms = static_cast<std::uint8_t>(value); break;
      default: return;
    }
  } else if (operatorIndex < 4 && fieldIndex >= 0 && fieldIndex < 11) {
    config::FmOperator& op = patch.operators[static_cast<std::size_t>(operatorIndex)];
    switch (fieldIndex) {
      case 0: op.mul = static_cast<std::uint8_t>(value); break;
      case 1: op.detune = static_cast<std::uint8_t>(value); break;
      case 2: op.totalLevel = static_cast<std::uint8_t>(value); break;
      case 3: op.rateScaling = static_cast<std::uint8_t>(value); break;
      case 4: op.attackRate = static_cast<std::uint8_t>(value); break;
      case 5: op.amplitudeModulation = value != 0; break;
      case 6: op.decayRate = static_cast<std::uint8_t>(value); break;
      case 7: op.sustainRate = static_cast<std::uint8_t>(value); break;
      case 8: op.sustainLevel = static_cast<std::uint8_t>(value); break;
      case 9: op.releaseRate = static_cast<std::uint8_t>(value); break;
      case 10: op.ssgEg = static_cast<std::uint8_t>(value); break;
      default: return;
    }
  } else {
    return;
  }
  instrument->hasFm = true;
  dirty_ = true;
  updateSummary();
  emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.status.changed")));
}

QString InstrumentPanel::fmSectionSummary() const {
  if (fmSection_ == nullptr) return QStringLiteral("fm: absent");
  const akseq::config::Instrument* instrument = selectedInstrument();
  if (instrument == nullptr) return QStringLiteral("fm: no selection");
  QString out = QStringLiteral("fm: visible=%1 hasFm=%2 operators=%3 algorithm=%4 feedback=%5")
                    .arg(fmSection_->isVisible() ? 1 : 0)
                    .arg(instrument->hasFm ? 1 : 0)
                    .arg(4)
                    .arg(instrument->fmPatch.algorithm)
                    .arg(instrument->fmPatch.feedback);
  for (int op = 0; op < 4; ++op) {
    const auto& value = instrument->fmPatch.operators[static_cast<std::size_t>(op)];
    out += QStringLiteral(" | op%1 mul=%2 dt=%3 tl=%4 rs=%5 ar=%6 am=%7 dr=%8 sr=%9 sl=%10 rr=%11 ssg=%12")
               .arg(op + 1)
               .arg(value.mul)
               .arg(value.detune)
               .arg(value.totalLevel)
               .arg(value.rateScaling)
               .arg(value.attackRate)
               .arg(value.amplitudeModulation ? 1 : 0)
               .arg(value.decayRate)
               .arg(value.sustainRate)
               .arg(value.sustainLevel)
               .arg(value.releaseRate)
               .arg(value.ssgEg);
  }
  return out;
}

akseq::config::TrackerEnvelope* InstrumentPanel::currentTrackerEnvelope() {
  akseq::config::Instrument* instrument = selectedInstrumentMutable();
  if (instrument == nullptr || !instrument->envelopes.present) return nullptr;
  const auto kind = static_cast<akseq::config::TrackerEnvelopeKind>(
      std::clamp(trackerEnvelopeKind_, 0, 2));
  return &instrument->envelopes.get(kind);
}

void InstrumentPanel::refreshEnvelopeSection() {
  if (envelopeSection_ == nullptr) return;
  akseq::config::Instrument* instrument = selectedInstrumentMutable();
  const bool show = loaded_ && tab_ == 0 && instrument != nullptr && instrument->envelopes.present;
  envelopeSection_->setVisible(show);
  if (!show) return;

  const bool wasLoading = loading_;
  loading_ = true;
  const auto kind = static_cast<akseq::config::TrackerEnvelopeKind>(
      std::clamp(trackerEnvelopeKind_, 0, 2));
  akseq::config::TrackerEnvelope& envelope = instrument->envelopes.get(kind);
  trackerVolumeButton_->setChecked(kind == akseq::config::TrackerEnvelopeKind::Volume);
  trackerPanButton_->setChecked(kind == akseq::config::TrackerEnvelopeKind::Panning);
  trackerPitchButton_->setChecked(kind == akseq::config::TrackerEnvelopeKind::Pitch);
  trackerEnabledButton_->setChecked(envelope.enabled);
  trackerLoopButton_->setChecked(envelope.loop);
  trackerSustainButton_->setChecked(envelope.sustain);
  trackerCutoffModeButton_->setVisible(kind == akseq::config::TrackerEnvelopeKind::Pitch);
  trackerCutoffModeButton_->setChecked(envelope.cutoffMode);
  trackerCurve_->setEnvelope(&envelope, kind);
  trackerCutoffField_->setValue(instrument->filterCutoff >= 0 ? instrument->filterCutoff : 127);
  trackerResonanceField_->setValue(instrument->filterResonance >= 0 ? instrument->filterResonance : 0);
  trackerCutoffUseButton_->setChecked(instrument->filterCutoffSet);
  trackerResonanceUseButton_->setChecked(instrument->filterResonanceSet);
  if (trackerNnaCombo_ != nullptr) {
    trackerNnaCombo_->setCurrentIndex(std::clamp(instrument->nna, 0, 3));
    trackerDctCombo_->setCurrentIndex(std::clamp(instrument->dct, 0, 3));
    trackerDcaCombo_->setCurrentIndex(std::clamp(instrument->dca, 0, 2));
  }
  loading_ = wasLoading;
}

void InstrumentPanel::markEnvelopeEdited() {
  if (loading_) return;
  akseq::config::Instrument* instrument = selectedInstrumentMutable();
  akseq::config::TrackerEnvelope* envelope = currentTrackerEnvelope();
  if (instrument == nullptr || envelope == nullptr) return;
  envelope->enabled = trackerEnabledButton_->isChecked();
  envelope->loop = trackerLoopButton_->isChecked();
  envelope->sustain = trackerSustainButton_->isChecked();
  if (trackerEnvelopeKind_ == 2) envelope->cutoffMode = trackerCutoffModeButton_->isChecked();
  // The loop/sustain indices are node positions; a removed node can leave them past the end. Clamp them
  // here, at the one place every gesture passes through, so the writer never emits an impossible range.
  const int last = std::max(0, static_cast<int>(envelope->points.size()) - 1);
  envelope->loopBegin = std::clamp(envelope->loopBegin, 0, last);
  envelope->loopEnd = std::clamp(envelope->loopEnd, 0, last);
  envelope->sustainBegin = std::clamp(envelope->sustainBegin, 0, last);
  envelope->sustainEnd = std::clamp(envelope->sustainEnd, 0, last);

  instrument->filterCutoff = trackerCutoffField_->value();
  instrument->filterResonance = trackerResonanceField_->value();
  instrument->filterCutoffSet = trackerCutoffUseButton_->isChecked();
  instrument->filterResonanceSet = trackerResonanceUseButton_->isChecked();

  dirty_ = true;
  refreshEnvelopeSection();
  updateSummary();
}

void InstrumentPanel::markNnaEdited() {
  if (loading_) return;
  akseq::config::Instrument* instrument = selectedInstrumentMutable();
  if (instrument == nullptr || !instrument->envelopes.present) return;
  if (trackerNnaCombo_ == nullptr) return;
  instrument->nna = std::clamp(trackerNnaCombo_->currentIndex(), 0, 3);
  instrument->dct = std::clamp(trackerDctCombo_->currentIndex(), 0, 3);
  instrument->dca = std::clamp(trackerDcaCombo_->currentIndex(), 0, 2);
  dirty_ = true;
  updateSummary();
}

void InstrumentPanel::retranslateNnaCombos() {
  static constexpr std::array<const char*, 4> kNnaKeys = {
      "instrument.nna.cut", "instrument.nna.continue", "instrument.nna.noteOff", "instrument.nna.fade"};
  static constexpr std::array<const char*, 4> kDctKeys = {
      "instrument.dct.off", "instrument.dct.note", "instrument.dct.sample", "instrument.dct.instrument"};
  static constexpr std::array<const char*, 3> kDcaKeys = {
      "instrument.dca.cut", "instrument.dca.noteOff", "instrument.dca.fade"};
  if (trackerNnaCombo_ != nullptr) {
    for (int i = 0; i < 4; ++i) {
      trackerNnaCombo_->setItemText(i, QString::fromStdString(akseq::loc::tr(kNnaKeys[static_cast<std::size_t>(i)])));
    }
  }
  if (trackerDctCombo_ != nullptr) {
    for (int i = 0; i < 4; ++i) {
      trackerDctCombo_->setItemText(i, QString::fromStdString(akseq::loc::tr(kDctKeys[static_cast<std::size_t>(i)])));
    }
  }
  if (trackerDcaCombo_ != nullptr) {
    for (int i = 0; i < 3; ++i) {
      trackerDcaCombo_->setItemText(i, QString::fromStdString(akseq::loc::tr(kDcaKeys[static_cast<std::size_t>(i)])));
    }
  }
}

void InstrumentPanel::onEnvelopePointAdded(int tick, int value) {
  akseq::config::TrackerEnvelope* envelope = currentTrackerEnvelope();
  if (envelope == nullptr) return;
  const akseq::config::TrackerEnvelopeRange range = akseq::config::trackerEnvelopeRange(
      static_cast<akseq::config::TrackerEnvelopeKind>(std::clamp(trackerEnvelopeKind_, 0, 2)));
  envelope->points.push_back({std::clamp(tick, 0, 9999), std::clamp(value, range.minimum, range.maximum)});
  std::stable_sort(envelope->points.begin(), envelope->points.end(),
                   [](const akseq::config::TrackerEnvelopePoint& a,
                      const akseq::config::TrackerEnvelopePoint& b) { return a.tick < b.tick; });
  markEnvelopeEdited();
}

void InstrumentPanel::onEnvelopePointMoved(int index, int tick, int value) {
  akseq::config::TrackerEnvelope* envelope = currentTrackerEnvelope();
  if (envelope == nullptr || index < 0 || index >= static_cast<int>(envelope->points.size())) return;
  const akseq::config::TrackerEnvelopeRange range = akseq::config::trackerEnvelopeRange(
      static_cast<akseq::config::TrackerEnvelopeKind>(std::clamp(trackerEnvelopeKind_, 0, 2)));
  envelope->points[static_cast<std::size_t>(index)] = {
      std::clamp(tick, 0, 9999), std::clamp(value, range.minimum, range.maximum)};
  std::stable_sort(envelope->points.begin(), envelope->points.end(),
                   [](const akseq::config::TrackerEnvelopePoint& a,
                      const akseq::config::TrackerEnvelopePoint& b) { return a.tick < b.tick; });
  markEnvelopeEdited();
}

void InstrumentPanel::onEnvelopePointRemoved(int index) {
  akseq::config::TrackerEnvelope* envelope = currentTrackerEnvelope();
  if (envelope == nullptr || index < 0 || index >= static_cast<int>(envelope->points.size())) return;
  envelope->points.erase(envelope->points.begin() + index);
  markEnvelopeEdited();
}

QString InstrumentPanel::trackerEnvelopeSummary() const {
  const akseq::config::Instrument* instrument = selectedInstrument();
  if (instrument == nullptr || !instrument->envelopes.present) return QStringLiteral("<none>");
  return QStringLiteral("tracker envelopes: %1 filterCutoff=%2/%3 filterResonance=%4/%5 nna=%6 dct=%7 dca=%8")
      .arg(trackerCurve_ != nullptr ? trackerCurve_->summary() : QStringLiteral("<no curve>"))
      .arg(instrument->filterCutoff)
      .arg(instrument->filterCutoffSet ? 1 : 0)
      .arg(instrument->filterResonance)
      .arg(instrument->filterResonanceSet ? 1 : 0)
      .arg(instrument->nna)
      .arg(instrument->dct)
      .arg(instrument->dca);
}

QColor InstrumentPanel::sampleColourForId(int sampleId) const {
  // THE SEQUENCER'S OWN SAMPLE COLOURS. `Theme::instrumentColour` is the same derivation the piano roll uses
  // for its note colours (the core's 16-entry `trackColour` table, lifted into the shell palette), so the key
  // bed, the sample chooser and the notation cannot disagree about which colour a sample is.
  if (sampleId < 0 || sampleId >= static_cast<int>(model_.samples.size())) return QColor();
  return theme_.instrumentColour(sampleId);
}

std::array<std::uint8_t, 8> InstrumentPanel::sampleAdsrFields(int sampleId) const {
  // The eight ADSR bytes are hardware and live in the BANK's articulation, not in the model's Sample.
  if (bank_ != nullptr && sampleId >= 0 && sampleId < static_cast<int>(bank_->articulationCount())) {
    return bank_->articulations[static_cast<std::size_t>(sampleId)].adsrFields;
  }
  return {};
}

std::array<std::uint8_t, 8> InstrumentPanel::previewFields() const {
  const akseq::config::Instrument* instrument = selectedInstrument();
  if (instrument != nullptr && mapSelectedRow_ >= 0) {
    if (instrument->kind == akseq::config::InstrumentKind::Drum) {
      if (mapSelectedRow_ < static_cast<int>(instrument->drumRecords.size())) {
        const akseq::config::InstrumentDrumRecord& record =
            instrument->drumRecords[static_cast<std::size_t>(mapSelectedRow_)];
        return akseq::config::composeInstrumentEnvelope(sampleAdsrFields(record.sample),
                                                       record.envelope);
      }
    } else if (mapSelectedRow_ < static_cast<int>(instrument->regions.size())) {
      const akseq::config::InstrumentRegion& region =
          instrument->regions[static_cast<std::size_t>(mapSelectedRow_)];
      return akseq::config::composeInstrumentEnvelope(sampleAdsrFields(region.sample),
                                                     region.envelope);
    }
  }
  // No highlighted row: the articulation's own envelope is what the pane can honestly show (the FF4-FF7
  // shape has no per-key map at all).
  return sampleAdsrFields(panelSample_);
}

void InstrumentPanel::updateEnvelopePreview() {
  if (envelopePreview_ == nullptr) return;
  const akseq::config::Instrument* instrument = selectedInstrument();
  const bool hasRow = instrument != nullptr && mapSelectedRow_ >= 0;
  const bool hasSample = bank_ != nullptr && panelSample_ >= 0 &&
                         panelSample_ < static_cast<int>(bank_->articulationCount());
  if (hasRow || hasSample) {
    envelopePreview_->setFields(previewFields());
  } else {
    envelopePreview_->clear();
  }
  if (previewHeading_ != nullptr) {
    previewHeading_->setText(QString::fromStdString(akseq::loc::tr("instrument.preview.heading")));
  }
  if (previewCaption_ != nullptr) {
    if (hasRow && instrument->kind == akseq::config::InstrumentKind::Drum &&
        mapSelectedRow_ < static_cast<int>(instrument->drumRecords.size())) {
      const akseq::config::InstrumentDrumRecord& record =
          instrument->drumRecords[static_cast<std::size_t>(mapSelectedRow_)];
      previewCaption_->setText(QString::fromStdString(akseq::loc::tr(
          "instrument.preview.record",
          {{"row", std::to_string(mapSelectedRow_ + 1)}, {"sample", std::to_string(record.sample)},
           {"key", std::to_string(record.key)}})));
    } else if (hasRow && mapSelectedRow_ < static_cast<int>(instrument->regions.size())) {
      const akseq::config::InstrumentRegion& region =
          instrument->regions[static_cast<std::size_t>(mapSelectedRow_)];
      previewCaption_->setText(QString::fromStdString(akseq::loc::tr(
          "instrument.preview.region",
          {{"row", std::to_string(mapSelectedRow_ + 1)}, {"sample", std::to_string(region.sample)},
           {"low", std::to_string(region.lowKey)}, {"high", std::to_string(region.highKey)}})));
    } else if (hasSample) {
      previewCaption_->setText(QString::fromStdString(akseq::loc::tr(
          "instrument.preview.sample", {{"sample", std::to_string(panelSample_)}})));
    } else {
      previewCaption_->setText(QString::fromStdString(akseq::loc::tr("instrument.preview.none")));
    }
  }
}

void InstrumentPanel::buildStripHeader(QVBoxLayout* column, akseq::config::InstrumentKind kind) {
  auto* header = new QWidget();
  header->setObjectName(QStringLiteral("stripHeader"));
  header->setAttribute(Qt::WA_StyledBackground, false);
  header->setFixedHeight(kStripHeaderHeight);
  auto* row = new QHBoxLayout(header);
  row->setContentsMargins(6, 0, 6, 0);
  row->setSpacing(kStripSpacing);
  const auto caption = [&](const char* key, int width) {
    // The effect column's word follows the running hardware (REVERB on PS1, ECHO on SNES); every other
    // caption has no {effect} placeholder, so passing the substitution is harmless for them.
    auto* label = new QLabel(QString::fromStdString(
                                 akseq::loc::tr(key, {{"effect", effectNameUpper_.toStdString()}})),
                             header);
    label->setObjectName(QStringLiteral("formLabel"));
    // THE LONG CAPTIONS WRAP: "SUSTAIN RATE" and "SUSTAIN MODE" do not fit a 58px knob column, and an
    // elided caption ("SUSTAIN RA…") reads as a different field. Two lines at the header's 26px height.
    // CENTRED, because the control under each caption is centred in its own slot and the user asked for the
    // labels to be centred too.
    label->setWordWrap(true);
    label->setFixedWidth(width);
    label->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
    row->addWidget(label);
  };
  caption("instrument.map.column.sample", kStripSampleWidth);
  if (kind == akseq::config::InstrumentKind::Drum) {
    caption("instrument.map.column.key", kStripKeyWidth);
    caption("instrument.map.column.relunity", kStripKeyWidth);
  } else {
    caption("instrument.map.column.low", kStripKeyWidth);
    caption("instrument.map.column.high", kStripKeyWidth);
  }
  if (tuningColumnsVisible()) {
    caption("instrument.map.column.coarse", kStripKeyWidth);
    caption("instrument.map.column.fine", kStripKeyWidth);
  }
  caption("instrument.map.column.volume", kStripKnobWidth);
  caption("instrument.map.column.pan", kStripKnobWidth);
  caption("instrument.map.column.attack", kStripKnobWidth);
  caption("instrument.map.column.sustainrate", kStripKnobWidth);
  caption("instrument.map.column.sustainmode", kStripKnobWidth);
  caption("instrument.map.column.release", kStripKnobWidth);
  caption("instrument.map.column.reverb", kStripSwitchWidth);
  row->addStretch(1);
  column->addWidget(header);
}

QWidget* InstrumentPanel::buildStrip(int row, akseq::config::InstrumentKind kind) {
  const akseq::config::Instrument* instrument = selectedInstrument();
  if (instrument == nullptr) return nullptr;
  const bool drum = kind == akseq::config::InstrumentKind::Drum;
  if (drum ? row >= static_cast<int>(instrument->drumRecords.size())
           : row >= static_cast<int>(instrument->regions.size())) {
    return nullptr;
  }

  auto* strip = new ChannelStrip(theme_, keyMapBody_);
  strip->setFixedHeight(kStripRowHeight);
  auto* layout = new QHBoxLayout(strip);
  layout->setContentsMargins(6, 6, 6, 6);
  layout->setSpacing(kStripSpacing);

  // ---- 1. THE SAMPLE, FIRST (the user: "Sample column should be first") ---------------------------
  //
  // A combo box rather than a plain field, and every row's text is drawn in that sample's sequencer colour:
  // "if also possible in the sample number chooser, we should change the font colour to match that colour".
  auto* sample = new QComboBox(strip);
  sample->setObjectName(QStringLiteral("stripSample"));
  sample->setFixedWidth(kStripSampleWidth);
  sample->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.map.tip.sample")));
  const int sampleValue = drum ? instrument->drumRecords[static_cast<std::size_t>(row)].sample
                               : instrument->regions[static_cast<std::size_t>(row)].sample;
  sample->addItem(QStringLiteral("—"), -1);
  sample->setItemData(0, QBrush(theme_.textDim), Qt::ForegroundRole);
  for (const akseq::config::Sample& entry : model_.samples) {
    const QColor colour = sampleColourForId(entry.id);
    sample->addItem(QStringLiteral("%1").arg(entry.id, 3, 10, QLatin1Char('0')), entry.id);
    sample->setItemData(sample->count() - 1,
                        colour.isValid() ? QBrush(colour) : QBrush(theme_.textPrimary),
                        Qt::ForegroundRole);
    sample->setItemData(sample->count() - 1,
                        QString::fromStdString(model_.labelForSample(entry.id)), Qt::ToolTipRole);
  }
  for (int index = 0; index < sample->count(); ++index) {
    if (sample->itemData(index).toInt() == sampleValue) {
      sample->setCurrentIndex(index);
      break;
    }
  }
  // THE CURRENT SAMPLE'S OWN COLOUR IN THE CLOSED FIELD TOO. Item foreground data colours the popup rows;
  // the closed field is painted by the style, so its colour is set on the widget when the selection moves.
  const auto tintSampleField = [this, sample](int sampleId) {
    const QColor colour = sampleColourForId(sampleId);
    sample->setStyleSheet(colour.isValid()
                              ? QStringLiteral("QComboBox { color: %1; }").arg(colour.name())
                              : QString());
  };
  tintSampleField(sampleValue);
  connect(sample, &QComboBox::currentIndexChanged, this,
          [this, sample, row, tintSampleField](int) {
            if (mapLoading_) return;
            const int chosen = sample->currentData().toInt();
            tintSampleField(chosen);
            selectMapRow(row);
            onMapValueEdited(row, MapField::Sample, chosen);
          });
  layout->addWidget(sample);

  // ---- 2. THE KEY FIELDS (text inputs, with STACKED arrows painted by `ValueSpin`) ----
  const auto addKeyField = [this, strip, layout, row](int value, MapField field, const char* tipKey) {
    auto* box = keyField(theme_, strip, value);
    box->setToolTip(QString::fromStdString(akseq::loc::tr(tipKey)));
    box->setChanged([this, row, field](int changed) {
      if (mapLoading_) return;
      selectMapRow(row);
      onMapValueEdited(row, field, changed);
    });
    layout->addWidget(box, 0, Qt::AlignVCenter);
  };
  if (drum) {
    addKeyField(instrument->drumRecords[static_cast<std::size_t>(row)].key, MapField::Key,
                "instrument.map.tip.key");
    addKeyField(instrument->drumRecords[static_cast<std::size_t>(row)].relUnityKey,
                MapField::RelUnity, "instrument.map.tip.relunity");
  } else {
    addKeyField(instrument->regions[static_cast<std::size_t>(row)].lowKey, MapField::LowKey,
                "instrument.map.tip.low");
    addKeyField(instrument->regions[static_cast<std::size_t>(row)].highKey, MapField::HighKey,
                "instrument.map.tip.high");
  }
  if (tuningColumnsVisible()) {
    const auto addTuneField = [this, strip, layout, row](int minimum, int maximum, int value,
                                                         MapField field, const char* tipKey) {
      auto* box = tuningField(theme_, strip, minimum, maximum, value);
      box->setToolTip(QString::fromStdString(akseq::loc::tr(tipKey)));
      box->setChanged([this, row, field](int changed) {
        if (mapLoading_) return;
        selectMapRow(row);
        onMapValueEdited(row, field, changed);
      });
      layout->addWidget(box, 0, Qt::AlignVCenter);
    };
    const int coarseVal = drum ? instrument->drumRecords[static_cast<std::size_t>(row)].coarseTune
                               : instrument->regions[static_cast<std::size_t>(row)].coarseTune;
    const int fineVal = drum ? instrument->drumRecords[static_cast<std::size_t>(row)].fineTune
                             : instrument->regions[static_cast<std::size_t>(row)].fineTune;
    addTuneField(-60, 60, coarseVal, MapField::CoarseTune, "instrument.map.tip.coarse");
    addTuneField(-99, 99, fineVal, MapField::FineTune, "instrument.map.tip.fine");
  }

  // ---- 3. THE KNOBS: volume, pan, then the four ADSR fields --------------------------------------
  //
  // The user: "Volume, Pan, ADSR settings should all be knobs." They are the SAME `Knob` the old envelope
  // pane used, now editable, so the control that shows a value is the control that changes it.
  const auto addKnob = [this, strip, layout, row](int maximum, int value,
                                                  Knob::Formatter formatter, const char* tipKey,
                                                  MapField field,
                                                  std::function<int(int)> toModel) {
    auto* knob = new Knob(theme_, maximum, [this, row, field, toModel](int changed) {
      selectMapRow(row);
      onMapValueEdited(row, field, toModel ? toModel(changed) : changed);
    }, strip, kStripKnobDiameter);
    knob->setValue(value);
    if (formatter) knob->setValueFormatter(std::move(formatter));
    // NO BODY FILL TO TURN OFF ANY MORE: the knob itself paints only its track and value arc (the user's
    // 2026-10-24 redesign), so the strip's own background — selected or not — shows through unchanged.
    knob->setToolTip(QString::fromStdString(akseq::loc::tr(tipKey)));
    layout->addWidget(knobCell(knob), 0, Qt::AlignVCenter);
  };
  const auto identity = [](int value) { return value; };
  if (drum) {
    const akseq::config::InstrumentDrumRecord& record =
        instrument->drumRecords[static_cast<std::size_t>(row)];
    addKnob(127, record.volume, {}, "instrument.map.tip.volume", MapField::Volume, identity);
    addKnob(127, clampTo(record.pan, 0, 127), {}, "instrument.map.tip.pan", MapField::Pan,
            identity);
    addKnob(255, clampTo(record.envelope.attack, 0, 255), {}, "instrument.map.tip.attack",
            MapField::Attack, identity);
    addKnob(127, clampTo(record.envelope.sustainRate, 0, 127), {},
            "instrument.map.tip.sustainrate", MapField::SustainRate, identity);
    addKnob(3, sustainModeIndex(record.envelope.sustainMode),
            [](int index) { return QString::number(sustainModeFromIndex(index)); },
            "instrument.map.tip.sustainmode", MapField::SustainMode, sustainModeFromIndex);
    addKnob(31, clampTo(record.envelope.releaseRate, 0, 31), {}, "instrument.map.tip.release",
            MapField::Release, identity);
  } else {
    const akseq::config::InstrumentRegion& region =
        instrument->regions[static_cast<std::size_t>(row)];
    addKnob(127, clampTo(region.volume, 0, 127), {}, "instrument.map.tip.volume", MapField::Volume,
            identity);
    // THE PAN'S LAST POSITION IS "INHERIT THE TRACK'S PAN" (-1 in the model): a region has no pan field in
    // the format (docs/79 section 79.5), so an untouched region must keep the sequence's pan rather than
    // force centre. The knob shows "—" there and writes -1.
    addKnob(128, region.pan < 0 ? 128 : clampTo(region.pan, 0, 127),
            [](int value) { return value >= 128 ? QStringLiteral("—") : QString::number(value); },
            "instrument.map.tip.pan", MapField::Pan,
            [](int value) { return value >= 128 ? -1 : value; });
    addKnob(255, clampTo(region.envelope.attack, 0, 255), {}, "instrument.map.tip.attack",
            MapField::Attack, identity);
    addKnob(127, clampTo(region.envelope.sustainRate, 0, 127), {},
            "instrument.map.tip.sustainrate", MapField::SustainRate, identity);
    addKnob(3, sustainModeIndex(region.envelope.sustainMode),
            [](int index) { return QString::number(sustainModeFromIndex(index)); },
            "instrument.map.tip.sustainmode", MapField::SustainMode, sustainModeFromIndex);
    addKnob(31, clampTo(region.envelope.releaseRate, 0, 31), {}, "instrument.map.tip.release",
            MapField::Release, identity);
  }

  // ---- 4. THE REVERB SWITCH, the mapping modal's on/off design ----------------------------------
  //
  // A drum record always carries a reverb bit; a melodic region carries -1 ("inherit the track's send"),
  // which the switch shows as its partially-checked state so the third value is visible rather than hidden
  // behind a modifier.
  auto* reverb = new QCheckBox(strip);
  reverb->setObjectName(QStringLiteral("stripSwitch"));
  reverb->setLayoutDirection(Qt::RightToLeft);
  reverb->setFixedWidth(kStripSwitchWidth);
  reverb->setToolTip(QString::fromStdString(
      akseq::loc::tr("instrument.map.tip.reverb", {{"effect", effectNameUpper_.toStdString()}})));
  const int reverbValue = drum ? (instrument->drumRecords[static_cast<std::size_t>(row)].reverb != 0 ? 1 : 0)
                               : instrument->regions[static_cast<std::size_t>(row)].reverb;
  const auto applySwitchWords = [reverb](int value) {
    reverb->setText(QString::fromStdString(akseq::loc::tr(
        value < 0 ? "instrument.switch.inherit" : value != 0 ? "instrument.switch.on"
                                                             : "instrument.switch.off")));
  };
  if (drum) {
    reverb->setChecked(reverbValue != 0);
  } else {
    // `setTristate` cycles Unchecked -> PartiallyChecked -> Checked -> Unchecked on a click. The mapping is
    // -1 = inherit (partial), 0 = off, 1 = on; the label is re-worded from the state so the switch says
    // which of the three it is in rather than relying on a dither the reader has to decode.
    reverb->setTristate(true);
    reverb->setCheckState(reverbValue < 0 ? Qt::PartiallyChecked
                                          : reverbValue != 0 ? Qt::Checked : Qt::Unchecked);
  }
  applySwitchWords(reverbValue);
  connect(reverb, &QCheckBox::checkStateChanged, this,
          [this, row, reverb, drum, applySwitchWords](Qt::CheckState state) {
    if (mapLoading_) return;
    int value = 0;
    if (drum) {
      value = state == Qt::Checked ? 1 : 0;
    } else if (state == Qt::PartiallyChecked) {
      value = -1;
    } else {
      value = state == Qt::Checked ? 1 : 0;
    }
    applySwitchWords(value);
    selectMapRow(row);
    onMapValueEdited(row, MapField::Reverb, value);
  });
  layout->addWidget(reverb, 0, Qt::AlignVCenter);

  strip->onSelected = [this, row]() { selectMapRow(row); };
  stripWidgets_.push_back(strip);
  stripsLayout_->addWidget(strip);
  return strip;
}

void InstrumentPanel::rebuildKeyMapStrips() {
  if (stripsLayout_ == nullptr) return;
  // STRUCTURAL REBUILD ONLY: a selection/kind/model/theme change, and ADD/REMOVE. A control's own callback
  // writes the model and never comes here (it would delete the widget that emitted the change).
  mapLoading_ = true;
  while (QLayoutItem* item = stripsLayout_->takeAt(0)) {
    if (QWidget* widget = item->widget()) {
      widget->hide();
      delete widget;
    }
    delete item;
  }
  stripWidgets_.clear();
  stripHeader_ = nullptr;

  const akseq::config::Instrument* instrument = selectedInstrument();
  const akseq::config::InstrumentKind kind = currentKind();
  const bool drum = kind == akseq::config::InstrumentKind::Drum;
  const int rows = instrument == nullptr
                       ? 0
                       : drum ? static_cast<int>(instrument->drumRecords.size())
                              : static_cast<int>(instrument->regions.size());

  // THE SECTION'S OWN WORDS, re-resolved here so `retranslate()` and a rebuild cannot disagree.
  if (keyMapHeading_ != nullptr) {
    keyMapHeading_->setText(QString::fromStdString(akseq::loc::tr("instrument.map.heading")));
  }
  if (keyMapKind_ != nullptr) {
    keyMapKind_->setText(QString::fromStdString(
        akseq::loc::tr(drum ? "instrument.map.drums" : "instrument.map.regions")));
  }
  if (mapAdd_ != nullptr) {
    mapAdd_->setText(
        QString::fromStdString(akseq::loc::tr(drum ? "instrument.map.add.kit" : "instrument.map.add")));
    mapAdd_->setToolTip(QString::fromStdString(
        akseq::loc::tr(drum ? "instrument.map.add.kit.tip" : "instrument.map.add.tip")));
  }
  if (mapRemove_ != nullptr) {
    mapRemove_->setText(QString::fromStdString(akseq::loc::tr("instrument.map.remove")));
    mapRemove_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.map.remove.tip")));
  }
  if (keyMapHint_ != nullptr) {
    keyMapHint_->setText(QString::fromStdString(akseq::loc::tr(
        "instrument.map.hint.none", {{"add", mapAdd_ != nullptr ? mapAdd_->text().toStdString() : ""}})));
  }
  if (previewHeading_ != nullptr) {
    previewHeading_->setText(QString::fromStdString(akseq::loc::tr("instrument.preview.heading")));
  }

  const bool hasMap = instrument != nullptr && rows > 0;
  const bool showTuningCols = tuningColumnsVisible();
  if (stripsHost_ != nullptr) {
    stripsHost_->setFixedWidth(kStripsColumnWidth +
                               (showTuningCols ? 2 * (kStripKeyWidth + kStripSpacing) : 0));
  }
  if (keyMapBody_ != nullptr) keyMapBody_->setVisible(hasMap);
  if (keyMapHint_ != nullptr) keyMapHint_->setVisible(!hasMap);
  if (hasMap) {
    buildStripHeader(stripsLayout_, kind);
    mapSelectedRow_ = clampTo(mapSelectedRow_ < 0 ? 0 : mapSelectedRow_, 0, rows - 1);
    for (int row = 0; row < rows; ++row) buildStrip(row, kind);
  } else {
    mapSelectedRow_ = -1;
  }
  mapLoading_ = false;
  applyStripSelection();
  updateMapButtons();
  updateInstrumentTuningWidgets();
  updateEnvelopePreview();
}

bool InstrumentPanel::tuningColumnsVisible() const {
  return akseq::config::supportsPerInstrumentSampleTuning(runningDriverId_);
}

void InstrumentPanel::updateInstrumentTuningWidgets() {
  if (tuningBlock_ == nullptr) return;
  const akseq::config::Instrument* instrument = selectedInstrument();
  const akseq::config::InstrumentKind kind = currentKind();
  const int rows = instrument == nullptr
                       ? 0
                       : (kind == akseq::config::InstrumentKind::Drum
                              ? static_cast<int>(instrument->drumRecords.size())
                              : static_cast<int>(instrument->regions.size()));
  const bool hasMap = instrument != nullptr && rows > 0;
  const bool visible = loaded_ && tab_ == 0 && instrument != nullptr && tuningColumnsVisible() && !hasMap;
  tuningBlock_->setVisible(visible);
  if (instrument != nullptr) {
    const bool prevLoading = loading_;
    loading_ = true;
    if (coarseKnob_ != nullptr) coarseKnob_->setValue(clampTo(instrument->coarseTune, -60, 60));
    if (fineKnob_ != nullptr) fineKnob_->setValue(clampTo(instrument->fineTune, -99, 99));
    loading_ = prevLoading;
  }
}

void InstrumentPanel::applyStripSelection() {
  for (std::size_t i = 0; i < stripWidgets_.size(); ++i) {
    if (auto* strip = static_cast<ChannelStrip*>(stripWidgets_[i])) {
      strip->setSelected(static_cast<int>(i) == mapSelectedRow_);
    }
  }
}

void InstrumentPanel::selectMapRow(int row) {
  const akseq::config::Instrument* instrument = selectedInstrument();
  if (instrument == nullptr) return;
  const int rows = instrument->kind == akseq::config::InstrumentKind::Drum
                       ? static_cast<int>(instrument->drumRecords.size())
                       : static_cast<int>(instrument->regions.size());
  if (rows == 0) return;
  if (row < 0) row = 0;
  if (row >= rows) row = rows - 1;
  if (mapSelectedRow_ == row) {
    applyStripSelection();
    return;
  }
  mapSelectedRow_ = row;
  applyStripSelection();
  updateEnvelopePreview();
  updateSummary();
}

void InstrumentPanel::updateMapButtons() {
  if (mapAdd_ == nullptr) return;
  const bool hasInstrument = loaded_ && tab_ == 0 && selectedInstrument() != nullptr;
  mapAdd_->setEnabled(hasInstrument);
  mapRemove_->setEnabled(hasInstrument && mapSelectedRow_ >= 0);
}

void InstrumentPanel::onMapValueEdited(int row, MapField field, int value) {
  if (mapLoading_ || !loaded_ || tab_ != 0) return;
  akseq::config::Instrument* instrument =
      instrumentRow_ >= 0 && instrumentRow_ < static_cast<int>(model_.instruments.size())
          ? &model_.instruments[static_cast<std::size_t>(instrumentRow_)]
          : nullptr;
  if (instrument == nullptr) return;
  const int lastSample = std::max(-1, static_cast<int>(model_.samples.size()) - 1);
  if (instrument->kind == akseq::config::InstrumentKind::Drum) {
    if (row < 0 || row >= static_cast<int>(instrument->drumRecords.size())) return;
    auto& record = instrument->drumRecords[static_cast<std::size_t>(row)];
    switch (field) {
      case MapField::Key: record.key = clampTo(value, 0, 127); break;
      case MapField::Sample: record.sample = clampTo(value, -1, lastSample); break;
      case MapField::RelUnity: record.relUnityKey = clampTo(value, 0, 127); break;
      case MapField::CoarseTune: record.coarseTune = clampTo(value, -60, 60); break;
      case MapField::FineTune: record.fineTune = clampTo(value, -99, 99); break;
      case MapField::Volume: record.volume = clampTo(value, 0, 127); break;
      case MapField::Pan: record.pan = clampTo(value, 0, 127); break;
      case MapField::Reverb: record.reverb = clampTo(value, 0, 1); break;
      case MapField::Attack: record.envelope.attack = clampTo(value, 0, 255); break;
      case MapField::SustainRate: record.envelope.sustainRate = clampTo(value, 0, 127); break;
      case MapField::SustainMode: record.envelope.sustainMode = sustainModeFromIndex(value); break;
      case MapField::Release: record.envelope.releaseRate = clampTo(value, 0, 31); break;
      case MapField::LowKey:
      case MapField::HighKey:
        break;
    }
    if (field == MapField::CoarseTune || field == MapField::FineTune) {
      emit instrumentTuningEdited(instrument->program, record.sample, record.coarseTune,
                                  record.fineTune);
    }
  } else {
    if (row < 0 || row >= static_cast<int>(instrument->regions.size())) return;
    auto& region = instrument->regions[static_cast<std::size_t>(row)];
    switch (field) {
      case MapField::LowKey: region.lowKey = clampTo(value, 0, 127); break;
      case MapField::HighKey: region.highKey = clampTo(value, 0, 127); break;
      case MapField::Sample: region.sample = clampTo(value, -1, lastSample); break;
      case MapField::CoarseTune: region.coarseTune = clampTo(value, -60, 60); break;
      case MapField::FineTune: region.fineTune = clampTo(value, -99, 99); break;
      case MapField::Volume: region.volume = clampTo(value, 0, 127); break;
      case MapField::Pan: region.pan = clampTo(value, -1, 127); break;
      case MapField::Reverb: region.reverb = clampTo(value, -1, 1); break;
      case MapField::Attack: region.envelope.attack = clampTo(value, 0, 255); break;
      case MapField::SustainRate: region.envelope.sustainRate = clampTo(value, 0, 127); break;
      case MapField::SustainMode: region.envelope.sustainMode = sustainModeFromIndex(value); break;
      case MapField::Release: region.envelope.releaseRate = clampTo(value, 0, 31); break;
      case MapField::Key:
      case MapField::RelUnity:
        break;
    }
    if (field == MapField::CoarseTune || field == MapField::FineTune) {
      emit instrumentTuningEdited(instrument->program, region.sample, region.coarseTune,
                                  region.fineTune);
    }
  }
  mapSelectedRow_ = row;
  dirty_ = true;
  // A MAP EDIT CHANGES WHAT THE KEYBOARD SHOWS (the ranges and the sample colours) and what the preview
  // shows (the envelope), so both follow it. Neither rebuilds the strips: the control that emitted the
  // change must survive it.
  pushKeyboardAssignments();
  updateEnvelopePreview();
  updateSummary();
  emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.status.mapchanged")));
}

void InstrumentPanel::onAddMapRow() {
  if (!loaded_ || tab_ != 0) return;
  if (instrumentRow_ < 0 || instrumentRow_ >= static_cast<int>(model_.instruments.size())) return;
  auto& instrument = model_.instruments[static_cast<std::size_t>(instrumentRow_)];
  const int firstSample = instrument.samples.empty() ? -1 : instrument.samples.front();
  if (instrument.kind == akseq::config::InstrumentKind::Drum) {
    akseq::config::InstrumentDrumRecord record;
    // THE KIT'S OWN KEYS: FF7's kit is twelve records at keys 24..35, so the first record is 24 and a
    // later one follows the last; the rest of the record is the struct's defaults (relUnity 60,
    // volume 127, pan 64 centre, reverb on).
    record.key = nextDrumKey(instrument.drumRecords);
    record.sample = firstSample;
    instrument.drumRecords.push_back(record);
    mapSelectedRow_ = static_cast<int>(instrument.drumRecords.size()) - 1;
  } else {
    // THE SPEC'S SEED: the whole keyboard, the first assigned sample, full volume, and pan/reverb left to
    // inherit the track's state (-1), which is the honest default for a melodic region.
    akseq::config::InstrumentRegion region;
    region.lowKey = 0;
    region.highKey = 127;
    region.sample = firstSample;
    region.volume = 127;
    region.pan = -1;
    region.reverb = -1;
    instrument.regions.push_back(region);
    mapSelectedRow_ = static_cast<int>(instrument.regions.size()) - 1;
  }
  dirty_ = true;
  rebuildKeyMapStrips();
  updateSummary();
  emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.status.mapchanged")));
}

void InstrumentPanel::onRemoveMapRow() {
  if (!loaded_ || tab_ != 0) return;
  if (instrumentRow_ < 0 || instrumentRow_ >= static_cast<int>(model_.instruments.size())) return;
  if (mapSelectedRow_ < 0) return;
  auto& instrument = model_.instruments[static_cast<std::size_t>(instrumentRow_)];
  if (instrument.kind == akseq::config::InstrumentKind::Drum) {
    if (mapSelectedRow_ >= static_cast<int>(instrument.drumRecords.size())) return;
    instrument.drumRecords.erase(instrument.drumRecords.begin() + mapSelectedRow_);
  } else {
    if (mapSelectedRow_ >= static_cast<int>(instrument.regions.size())) return;
    instrument.regions.erase(instrument.regions.begin() + mapSelectedRow_);
  }
  dirty_ = true;
  rebuildKeyMapStrips();
  updateSummary();
  emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.status.mapchanged")));
}

// =====================================================================================================
// THE FF8/FF9 INSTRUMENT STANDARD, part 2: the driver capability report (the modal)
// =====================================================================================================

QString InstrumentPanel::runningDriverId() const {
  return QString::fromStdString(runningDriverId_);
}

const akseq::config::DriverInstrumentProfile& InstrumentPanel::runningProfile() const {
  if (const akseq::config::DriverInstrumentProfile* profile =
          akseq::config::instrumentProfileForDriver(runningDriverId_)) {
    return *profile;
  }
  // The static_asserts in config/instrument_standard.cpp make this unreachable for a registry id; the
  // fallback keeps the reference contract if a stale settings value ever named a removed driver.
  return akseq::config::defaultInstrumentProfile();
}

QString InstrumentPanel::applicationName() const {
  // ONE DERIVATION, shared with the dialog: the build's real verdict comes from the output-writer
  // registry (a writable writer is an encoder even when its opcodes are not FF7's; a read-only writer is
  // playback-only). One word for the summary and for the modal's sentence.
  return QString::fromLatin1(akseq::config::instrumentEffectApplicationWord(
      akseq::config::instrumentEffectApplication(runningDriverId_, runningProfile(), currentKind())));
}

void InstrumentPanel::setEffectName(const QString& upperName) {
  if (effectNameUpper_ == upperName) return;
  effectNameUpper_ = upperName;
  // The strips resolve EVERY column caption and tooltip at build time, so a re-word means a rebuild — the
  // same mechanism `retranslate()` uses for a language change (`rebuildKeyMapStrips`).
  if (keyMapBody_ != nullptr) rebuildKeyMapStrips();
}

void InstrumentPanel::setOutputDriverId(const std::string& driverId) {
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(driverId);
  // AN UNKNOWN ID IS A REAL STATE (an old settings file naming a removed driver): the pane falls back to
  // the default driver's profile rather than inventing a title, and the modal's OUTPUT DRIVER line says
  // "(unknown driver)" only when even the fallback could not be resolved.
  runningDriverId_ = driver != nullptr ? driverId : std::string(akseq::config::defaultDriver().id);
  runningDriverTitleKey_ = driver != nullptr ? std::string(driver->title) : std::string();
  if (destinationsButton_ != nullptr) {
    destinationsButton_->setText(
        QString::fromStdString(akseq::loc::tr("instrument.dest.open")));
    const std::string driverTitle =
        runningDriverTitleKey_.empty() ? std::string(akseq::loc::tr("driver.unknown"))
                                       : std::string(akseq::loc::tr(runningDriverTitleKey_));
    destinationsButton_->setToolTip(QString::fromStdString(
        akseq::loc::tr("instrument.dest.open.tip", {{"driver", driverTitle}})));
  }
  if (keyMapBody_ != nullptr) {
    rebuildKeyMapStrips();
  } else {
    updateInstrumentTuningWidgets();
  }
  refreshFmSection();
  updateSummary();
}

void InstrumentPanel::setSourceDriverId(const std::string& driverId) {
  // THE BANK'S OWN ID WINS. After an FF4/FF5/FF6/CT import the shell's `driverId_` is the OUTPUT driver
  // (ff7), while the bank still knows it was built from ff4/ff5/ff6/ct; only an empty bank id (a PSF bank,
  // or a builder that does not stamp one) falls back to the shell's provenance id.
  sourceDriverId_ =
      bank_ != nullptr && !bank_->sourceDriverId.empty() ? bank_->sourceDriverId : driverId;
  applyDefinitionSources();
  if (instrumentRow_ >= 0 && instrumentRow_ < static_cast<int>(model_.instruments.size())) {
    showInstrument(instrumentRow_);
  }
}

void InstrumentPanel::applyDefinitionSources() {
  definitionSources_.clear();
  definitionArticulationSources_.clear();
  definitionArticulationNames_.clear();
  definitionArticulationPatches_.clear();
  const std::string json = akseq::config::readInstrumentCatalog(sourceDriverId_, "instruments");
  if (json.empty()) return;  // FF6/CT: the bank carries the same fact
  akseq::config::InstrumentModel catalogue;
  std::string error;
  if (!akseq::config::loadInstrumentJson(json, catalogue, &error)) return;

  // ---- WHICH KEY SPACE THE CATALOGUE IS IN, AND WHY THAT HAD TO BE ASKED --------------------------
  //
  // `instrument.program` is NOT always a program. Every source-keyed catalogue this build reads counts
  // in the GAME's own numbering: FF4's `ff4.instruments.json` is keyed by the CARTRIDGE SAMPLE ID
  // (1..22 and 100..106), FF5's by its library index. Only the FF7 catalogue is keyed by ProgramChange
  // number. Joining a source-keyed catalogue through `articulationForProgram` therefore crossed two
  // number spaces through that function's `program % rows` fallback, and the visible result was the
  // reported defect: an FF4 `.spc` bank of SIX rows gave its first row the Source text of sample id
  // 102 (`102 % 6 == 0`) and its neighbours ids 100/101's texts, while the catalogue's NAMES were never
  // applied at all because nothing on this path read `name`.
  //
  // THE BANK SAYS WHICH SPACE IT IS IN. `AkaoArticulation::sourceSampleId` is the source's own sample id
  // for the row's bytes, resolved by content when the bank was built from a snapshot
  // (`buildFf4SpcBankForImport`). When any row carries one, the catalogue is joined BY THAT ID - never
  // through a program - and a row the cartridge does not account for (a leftover from the previously
  // loaded song) is left with no catalogue text rather than borrowing a neighbour's.
  const bool bankCarriesSampleIds = [this] {
    if (bank_ == nullptr) return false;
    for (const akseq::play::AkaoArticulation& articulation : bank_->articulations) {
      if (articulation.sourceSampleId >= 0) return true;
    }
    return false;
  }();
  for (const auto& instrument : catalogue.instruments) {
    if (bankCarriesSampleIds) {
      for (std::size_t row = 0; row < bank_->articulations.size(); ++row) {
        if (bank_->articulations[row].sourceSampleId != instrument.program) continue;
        if (!instrument.source.empty()) definitionArticulationSources_[row] = instrument.source;
        if (!instrument.name.empty()) definitionArticulationNames_[row] = instrument.name;
        // A GM number is a property of the definition, like the name: the bank carries none, so
        // without this every FF4 snapshot row showed the model's "unassigned" 80.
        if (instrument.generalMidiPatch >= 0) definitionArticulationPatches_[row] = instrument.generalMidiPatch;
      }
      continue;
    }
    if (instrument.source.empty()) continue;
    definitionSources_[instrument.program] = instrument.source;
    if (bank_ != nullptr && !bank_->articulations.empty()) {
      definitionArticulationSources_[bank_->articulationForProgram(instrument.program)] =
          instrument.source;
    }
  }
  if (model_.instruments.empty()) return;
  // ALSO PUT IT ON THE MODEL, so the Samples tab and any model reader see the same text while this model
  // is current. The cache above is what `showInstrument` trusts when the target catalogue overwrites it.
  //
  // A 1:1 BANK-DERIVED MODEL'S ARRANGEMENT IS THE BANK'S: `modelFromBank` builds one instrument and one
  // sample per articulation, in articulation order, so row i of either is articulation i. That is the
  // only place a source-keyed catalogue's name can land, and it is what makes the pane read "strings",
  // "flute", "timpani" instead of "Sample 01", "Sample 02", "Sample 03".
  if (bankCarriesSampleIds) {
    for (std::size_t row = 0; row < model_.samples.size() && bank_ != nullptr &&
                             row < bank_->articulations.size();
         ++row) {
      if (const auto found = definitionArticulationSources_.find(row);
          found != definitionArticulationSources_.end()) {
        model_.samples[row].source = found->second;
      }
      if (const auto found = definitionArticulationNames_.find(row);
          found != definitionArticulationNames_.end()) {
        model_.samples[row].name = found->second;
      }
      if (const auto found = definitionArticulationPatches_.find(row);
          found != definitionArticulationPatches_.end()) {
        model_.samples[row].generalMidiPatch = found->second;
      }
    }
    for (std::size_t row = 0; row < model_.instruments.size(); ++row) {
      if (const auto found = definitionArticulationSources_.find(row);
          found != definitionArticulationSources_.end()) {
        model_.instruments[row].source = found->second;
      }
      if (const auto found = definitionArticulationNames_.find(row);
          found != definitionArticulationNames_.end()) {
        model_.instruments[row].name = found->second;
      }
      if (const auto found = definitionArticulationPatches_.find(row);
          found != definitionArticulationPatches_.end()) {
        model_.instruments[row].generalMidiPatch = found->second;
      }
    }
    return;
  }
  for (auto& instrument : model_.instruments) {
    const auto found = definitionSources_.find(instrument.program);
    if (found != definitionSources_.end()) instrument.source = found->second;
  }
  for (auto& sample : model_.samples) {
    const auto found = definitionSources_.find(sample.id);
    if (found != definitionSources_.end()) sample.source = found->second;
  }
}

void InstrumentPanel::openDestinationsDialog() {
  // THE MODAL OWNS THE CAPABILITY REPORT NOW (the user: "we should likely move it to a modal because it's
  // making the instrument pane messy"). It asks the core's driver table, not this pane, so the table and
  // the modal cannot describe different storage.
  InstrumentDestinationsDialog dialog(theme_, runningDriverId_, currentKind(), this);
  dialog.exec();
}

void InstrumentPanel::openInstrumentExportDialog(bool individual) {
  if (!loaded_ || model_.instruments.empty()) {
    QMessageBox::information(this, QString::fromStdString(akseq::loc::tr("instrument.export.title")),
                             QString::fromStdString(akseq::loc::tr("instrument.export.noBank")));
    return;
  }
  int instrumentIndex = -1;
  QString instrumentName;
  if (individual) {
    if (instrumentRow_ < 0 || instrumentRow_ >= static_cast<int>(model_.instruments.size())) {
      QMessageBox::information(this, QString::fromStdString(akseq::loc::tr("instrument.export.title")),
                               QString::fromStdString(akseq::loc::tr("instrument.export.noBank")));
      return;
    }
    instrumentIndex = instrumentRow_;
    instrumentName = QString::fromStdString(model_.instruments[static_cast<std::size_t>(instrumentRow_)].name);
    if (instrumentName.isEmpty()) instrumentName = tr("Program %1").arg(instrumentRow_);
  }

  InstrumentExportDialog dialog(theme_, individual, instrumentName, instrumentCount(), sampleCount(), this);
  if (dialog.exec() != QDialog::Accepted) return;
  akseq::exporter::InstrumentExportOptions options;
  options.format = dialog.format();
  options.instrumentIndex = instrumentIndex;
  options.includeEnvelope = dialog.includeEnvelope();
  options.includeVibrato = dialog.includeVibrato();
  options.includeChipsynthCcMatrix = dialog.includeChipsynthCcMatrix();

  const auto text = [](const char* key, std::initializer_list<akseq::loc::Substitution> vars = {}) {
    return QString::fromStdString(akseq::loc::tr(key, vars));
  };
  const auto safeStem = [](QString value) {
    value.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]+")), QStringLiteral("_"));
    while (value.startsWith('_')) value.remove(0, 1);
    while (value.endsWith('_')) value.chop(1);
    if (value.isEmpty()) value = QStringLiteral("instrument_bank");
    return value.left(64);
  };
  const QString stem = safeStem(individual ? instrumentName : QStringLiteral("instrument_bank"));
  const bool bulk = !individual && options.format != akseq::exporter::InstrumentExportFormat::Sf2;
  QString destination;
  if (bulk) {
    const char* titleKey = options.format == akseq::exporter::InstrumentExportFormat::Sfz
                               ? "instrument.export.chooseSfzFolder"
                               : "instrument.export.chooseSfcFolder";
    destination = QFileDialog::getExistingDirectory(this, text(titleKey), QString());
    if (destination.isEmpty()) return;
    const QString pattern = options.format == akseq::exporter::InstrumentExportFormat::Sfz
                                ? QStringLiteral("*.sfz")
                                : QStringLiteral("*.fermatax");
    if (!QDir(destination).entryList({pattern}, QDir::Files).isEmpty()) {
      if (QMessageBox::question(this, text("instrument.export.overwrite.title"),
                                text("instrument.export.overwrite"),
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
      }
    }
  } else {
    QString filter;
    QString extension;
    const char* titleKey = "instrument.export.chooseSf2";
    if (options.format == akseq::exporter::InstrumentExportFormat::Sfz) {
      filter = text("instrument.export.filter.sfz");
      extension = QStringLiteral("sfz");
      titleKey = "instrument.export.chooseSfzFile";
    } else if (options.format == akseq::exporter::InstrumentExportFormat::ChipsynthSfc) {
      filter = text("instrument.export.filter.sfc");
      extension = QStringLiteral("fermatax");
      titleKey = "instrument.export.chooseSfcFile";
    } else {
      filter = text("instrument.export.filter.sf2");
      extension = QStringLiteral("sf2");
    }
    // Use the platform's native Save dialog (matching io_dialogs.cpp's chooseSaveFile).
    QFileDialog saveDialog(this, text(titleKey));
    saveDialog.setAcceptMode(QFileDialog::AcceptSave);
    saveDialog.setFileMode(QFileDialog::AnyFile);
    saveDialog.setNameFilter(QStringLiteral("%1;;%2").arg(filter, text("io.filter.allFiles")));
    saveDialog.setDefaultSuffix(extension);
    saveDialog.selectFile(stem + QStringLiteral(".") + extension);
    saveDialog.setOption(QFileDialog::DontConfirmOverwrite, false);
    if (saveDialog.exec() != QDialog::Accepted) return;
    const QStringList selected = saveDialog.selectedFiles();
    if (selected.isEmpty() || selected.first().isEmpty()) return;
    destination = selected.first();
    const QString suffix = QStringLiteral(".") + extension;
    if (!destination.endsWith(suffix, Qt::CaseInsensitive)) destination += suffix;
  }

  // The template is data, stored under library/samples/ alongside kick.wav and other assets.
  if (options.format == akseq::exporter::InstrumentExportFormat::ChipsynthSfc) {
    QStringList templateCandidates;
    QDir appDir(QCoreApplication::applicationDirPath());
    for (int depth = 0; depth <= 3; ++depth) {
      templateCandidates << appDir.filePath(QStringLiteral("library/samples/chipsynth_sfc_template.fermatax"));
      if (!appDir.cdUp()) break;
    }
    templateCandidates << QDir::current().filePath(QStringLiteral("library/samples/chipsynth_sfc_template.fermatax"));
    for (const QString& candidate : templateCandidates) {
      if (QFileInfo::exists(candidate)) {
        options.templatePath = candidate.toUtf8().toStdString();
        break;
      }
    }
  }

  QApplication::setOverrideCursor(Qt::WaitCursor);
  const akseq::exporter::InstrumentExportResult result =
      akseq::exporter::exportInstruments(destination.toUtf8().toStdString(), model_, bank_,
                                         options);
  QApplication::restoreOverrideCursor();
  if (!result.ok) {
    QMessageBox::warning(this, text("instrument.export.failed.title"),
                         text("instrument.export.failed", {{"error", result.error}}));
    emit statusMessage(QString::fromStdString("Instrument export failed: " + result.error));
    return;
  }
  QStringList report;
  constexpr std::size_t kReportLimit = 16;
  for (std::size_t i = 0; i < result.report.size() && i < kReportLimit; ++i) {
    report << QString::fromStdString(result.report[i]);
  }
  if (result.report.size() > kReportLimit) {
    report << tr("%n more line(s)", "", static_cast<int>(result.report.size() - kReportLimit));
  }
  const QString done = text("instrument.export.done", {{"count", std::to_string(result.files.size())},
                                                       {"destination", QFileInfo(destination).absoluteFilePath().toStdString()}});
  const QString detail = report.isEmpty() ? done : done + QStringLiteral("\n\n") + report.join(QStringLiteral("\n"));
  emit statusMessage(done);
  QMessageBox::information(this, text("instrument.export.done.title"), detail);
}

// =====================================================================================================
// THE HEADLESS READBACK: the key map, the preview, the driver standard, and the layout order
// =====================================================================================================

QString InstrumentPanel::instrumentMapSummary() const {
  const akseq::config::Instrument* instrument = selectedInstrument();
  const akseq::config::InstrumentKind kind = currentKind();
  const QString mode = instrument == nullptr
                           ? QStringLiteral("none")
                           : kind == akseq::config::InstrumentKind::Drum ? QStringLiteral("drums")
                                                                        : QStringLiteral("regions");
  QString out = QStringLiteral("map kind=%1 row=%2 regions=%3 drums=%4 strips=%5 selected=%6\n")
                    .arg(mode)
                    .arg(instrumentRow_)
                    .arg(instrument == nullptr ? 0 : static_cast<int>(instrument->regions.size()))
                    .arg(instrument == nullptr ? 0 : static_cast<int>(instrument->drumRecords.size()))
                    .arg(static_cast<int>(stripWidgets_.size()))
                    .arg(mapSelectedRow_);
  if (instrument == nullptr) {
    out += QStringLiteral("  (no instrument selected)\n");
  } else if (kind == akseq::config::InstrumentKind::Drum) {
    for (std::size_t i = 0; i < instrument->drumRecords.size(); ++i) {
      const akseq::config::InstrumentDrumRecord& record = instrument->drumRecords[i];
      out += QStringLiteral(
                 "  drum[%1] key=%2 sample=%3 relUnity=%4 volume=%5 pan=%6 reverb=%7 env=%8/%9/%10/%11\n")
                 .arg(static_cast<int>(i))
                 .arg(record.key)
                 .arg(record.sample)
                 .arg(record.relUnityKey)
                 .arg(record.volume)
                 .arg(record.pan)
                 .arg(record.reverb)
                 .arg(record.envelope.attack)
                 .arg(record.envelope.sustainRate)
                 .arg(record.envelope.sustainMode)
                 .arg(record.envelope.releaseRate);
    }
  } else {
    for (std::size_t i = 0; i < instrument->regions.size(); ++i) {
      const akseq::config::InstrumentRegion& region = instrument->regions[i];
      out += QStringLiteral(
                 "  region[%1] low=%2 high=%3 sample=%4 volume=%5 pan=%6 reverb=%7 env=%8/%9/%10/%11\n")
                 .arg(static_cast<int>(i))
                 .arg(region.lowKey)
                 .arg(region.highKey)
                 .arg(region.sample)
                 .arg(region.volume)
                 .arg(region.pan)
                 .arg(region.reverb)
                 .arg(region.envelope.attack)
                 .arg(region.envelope.sustainRate)
                 .arg(region.envelope.sustainMode)
                 .arg(region.envelope.releaseRate);
    }
  }
  out += QStringLiteral("preview points=%1 hasCurve=%2 row=%3 heading=\"%4\" caption=\"%5\"\n")
             .arg(envelopePreview_ != nullptr ? envelopePreview_->pointCount() : 0)
             .arg(envelopePreview_ != nullptr && envelopePreview_->hasCurve() ? 1 : 0)
             .arg(mapSelectedRow_)
             .arg(previewHeading_ != nullptr ? previewHeading_->text() : QString())
             .arg(previewCaption_ != nullptr ? previewCaption_->text() : QString());
  if (keyboard_ != nullptr) {
    out += QStringLiteral("keyboard sampleColours=%1 numbersBottomGap=%2 numberedKeys=%3\n")
               .arg(keyboard_->sampleColouredKeyCount())
               .arg(keyboard_->numberBottomGap())
               .arg(keyboard_->numberedKeyCount());
  }

  const auto plan = akseq::config::planInstrumentEffects(runningProfile(), kind);
  out += QStringLiteral("dest driver=\"%1\" rows=%2 application=%3\n")
             .arg(runningDriverId())
             .arg(akseq::config::kInstrumentEffectCount)
             .arg(applicationName());
  for (int i = 0; i < akseq::config::kInstrumentEffectCount; ++i) {
    const akseq::config::EffectMethod& method = plan[static_cast<std::size_t>(i)].method;
    out += QStringLiteral("  dest[%1] effect=%2 storage=%3 carrier=%4\n")
               .arg(i)
               .arg(QString::fromStdString(akseq::loc::tr(
                   akseq::config::instrumentEffectNameKey(
                       static_cast<akseq::config::InstrumentEffect>(i)),
                   {{"effect", effectNameUpper_.toStdString()}})))
               .arg(QString::fromStdString(
                   akseq::loc::tr(akseq::config::effectStorageNameKey(method.storage))))
               .arg(method.carrier.empty() ? QStringLiteral("-")
                                           : QString::fromStdString(std::string(method.carrier)));
  }
  return out;
}

void InstrumentPanel::retranslate() {
  // The field block: three labels, the Type label and the two switch halves, each from the key it was built
  // with. The switch's tooltips carry the EVIDENCE about a drum kit, so they are rebuilt by the same code that
  // set them rather than re-worded here.
  if (nameLabel_ != nullptr) nameLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.name")));
  if (sourceLabel_ != nullptr) {
    sourceLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.source")));
  }
  if (gmLabel_ != nullptr) gmLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.gmpatch")));
  if (gmDrumNoteLabel_ != nullptr) {
    gmDrumNoteLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.gmdrumnote")));
  }
  if (gmDrumNote_ != nullptr) {
    gmDrumNote_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.gmdrumnote.set")));
  }
  if (typeLabel_ != nullptr) typeLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.kind")));
  if (exportButton_ != nullptr) {
    exportButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.export")));
    exportButton_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.export.hint")));
  }
  if (fullBankExportButton_ != nullptr) {
    fullBankExportButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.export.bank")));
    fullBankExportButton_->setToolTip(
        QString::fromStdString(akseq::loc::tr("instrument.export.bank.hint")));
  }
  if (gainReadoutLabel_ != nullptr) {
    gainReadoutLabel_->setToolTip(
        QString::fromStdString(akseq::loc::tr("instrument.gain.tooltip")));
    updateGainReadout();
  }
  if (vibratoHeading_ != nullptr) {
    vibratoHeading_->setText(QString::fromStdString(akseq::loc::tr("instrument.vibrato")));
  }
  if (vibratoRateLabel_ != nullptr) {
    vibratoRateLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.vibrato.rate")));
  }
  if (vibratoDepthLabel_ != nullptr) {
    vibratoDepthLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.vibrato.depth")));
  }
  if (vibratoDelayLabel_ != nullptr) {
    vibratoDelayLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.vibrato.delay")));
  }
  for (QDoubleSpinBox* box : {vibratoRate_, vibratoDepth_, vibratoDelay_}) {
    if (box != nullptr) {
      box->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.vibrato.tooltip")));
    }
  }
  if (coarseKnobLabel_ != nullptr) {
    coarseKnobLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.map.column.coarse")));
  }
  if (fineKnobLabel_ != nullptr) {
    fineKnobLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.map.column.fine")));
  }
  if (coarseKnob_ != nullptr) {
    coarseKnob_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.map.tip.coarse")));
  }
  if (fineKnob_ != nullptr) {
    fineKnob_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.map.tip.fine")));
  }
  if (kindMelodic_ != nullptr) {
    kindMelodic_->setText(QString::fromStdString(akseq::loc::tr("instrument.kind.melodic")));
    kindMelodic_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.kind.set.melodic")));
  }
  if (kindDrum_ != nullptr) {
    kindDrum_->setText(QString::fromStdString(akseq::loc::tr("instrument.kind.drum")));
    kindDrum_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.kind.set.drum")));
  }
  // THE DESTINATIONS BUTTON AND THE KEY MAP'S STRIPS. The strips are REBUILT rather than re-worded: every
  // column caption, tooltip and the switch's ON/OFF/INHERIT word is resolved at build time, so a rebuilt
  // strip is the only way a storage or state word changes language.
  if (destinationsButton_ != nullptr) {
    const std::string driverTitle =
        runningDriverTitleKey_.empty() ? std::string(akseq::loc::tr("driver.unknown"))
                                       : std::string(akseq::loc::tr(runningDriverTitleKey_));
    destinationsButton_->setText(
        QString::fromStdString(akseq::loc::tr("instrument.dest.open")));
    destinationsButton_->setToolTip(QString::fromStdString(
        akseq::loc::tr("instrument.dest.open.tip", {{"driver", driverTitle}})));
  }
  if (keyMapSection_ != nullptr) {
    rebuildKeyMapStrips();
  }
  if (previewHeading_ != nullptr) {
    previewHeading_->setText(QString::fromStdString(akseq::loc::tr("instrument.preview.heading")));
  }
  // THE TRACKER ENVELOPE SECTION (docs/221), re-worded from the keys it was built with.
  if (trackerEnvelopeHeading_ != nullptr) {
    trackerEnvelopeHeading_->setText(
        QString::fromStdString(akseq::loc::tr("instrument.envelope.heading")));
  }
  if (trackerVolumeButton_ != nullptr) {
    trackerVolumeButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.envelope.volume")));
  }
  if (trackerPanButton_ != nullptr) {
    trackerPanButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.envelope.pan")));
  }
  if (trackerPitchButton_ != nullptr) {
    trackerPitchButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.envelope.pitch")));
  }
  if (trackerEnabledButton_ != nullptr) {
    trackerEnabledButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.envelope.enabled")));
  }
  if (trackerLoopButton_ != nullptr) {
    trackerLoopButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.envelope.loop")));
  }
  if (trackerSustainButton_ != nullptr) {
    trackerSustainButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.envelope.sustain")));
  }
  if (trackerCutoffModeButton_ != nullptr) {
    trackerCutoffModeButton_->setText(
        QString::fromStdString(akseq::loc::tr("instrument.envelope.cutoffMode")));
    trackerCutoffModeButton_->setToolTip(
        QString::fromStdString(akseq::loc::tr("instrument.envelope.cutoffMode.tip")));
  }
  if (trackerEnvelopeHint_ != nullptr) {
    trackerEnvelopeHint_->setText(QString::fromStdString(akseq::loc::tr("instrument.envelope.hint")));
  }
  if (trackerFilterHeading_ != nullptr) {
    trackerFilterHeading_->setText(
        QString::fromStdString(akseq::loc::tr("instrument.filter.heading")));
  }
  if (trackerCutoffUseButton_ != nullptr) {
    trackerCutoffUseButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.filter.use")));
    trackerCutoffUseButton_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.filter.use.tip")));
  }
  if (trackerResonanceUseButton_ != nullptr) {
    trackerResonanceUseButton_->setText(QString::fromStdString(akseq::loc::tr("instrument.filter.use")));
    trackerResonanceUseButton_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.filter.use.tip")));
  }
  if (trackerFilterHint_ != nullptr) {
    trackerFilterHint_->setText(QString::fromStdString(akseq::loc::tr("instrument.filter.hint")));
  }
  if (trackerNnaHeading_ != nullptr) {
    trackerNnaHeading_->setText(QString::fromStdString(akseq::loc::tr("instrument.nna.heading")));
  }
  if (trackerNnaHint_ != nullptr) {
    trackerNnaHint_->setText(QString::fromStdString(akseq::loc::tr("instrument.nna.hint")));
  }
  if (trackerNnaCombo_ != nullptr) {
    trackerNnaCombo_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.nna.tip")));
    trackerDctCombo_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.dct.tip")));
    trackerDcaCombo_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.dca.tip")));
  }
  retranslateNnaCombos();
  updateEnvelopePreview();
  refreshEnvelopeSection();
  // The panes' own words, then this pane's heading through the one function that sets it.
  if (sampleView_ != nullptr) sampleView_->retranslate();
  // The list rows carry names from the MODEL and the unit words in their tooltips, so they are rebuilt rather
  // than re-worded; the selection is re-shown by `rebuildList` itself.
  rebuildList();
  updateSummary();
}

QString InstrumentPanel::gainReadoutText() const {
  // THE PER-INSTRUMENT GAIN READOUT (docs/193). FF4's GAIN rate is a FIXED property of each instrument in the
  // game's sound bank: docs/45 §3 measured all 22, and docs/27 §2/§5 records that the driver routine which
  // loads the initial per-voice GAIN byte has not been located - so there is no song setting to author and
  // nothing here is editable. The bank carries the measured rate; this sentence states it. Rate 0 is a real
  // value (the HOLD), which is why the bank's "unknown" marker is 0xFF and every non-FF4 bank declines.
  if (bank_ == nullptr || modelOwnsList_ || tab_ != 0) return QString();
  if (instrumentRow_ < 0 || instrumentRow_ >= static_cast<int>(bank_->articulations.size())) return QString();
  const unsigned rate = bank_->articulations[static_cast<std::size_t>(instrumentRow_)].gainRate;
  if (rate == 0xFF) return QString();
  if (rate == 0) return QString::fromStdString(akseq::loc::tr("instrument.gain.hold"));
  const double seconds = akseq::play::ff4GainRateChipLawSilenceMs(rate) / 1000.0;
  return QString::fromStdString(akseq::loc::tr(
      "instrument.gain.readout",
      {{"rate", std::to_string(rate)}, {"seconds", QString::number(seconds, 'f', 2).toStdString()}}));
}

void InstrumentPanel::updateGainReadout() {
  if (gainReadoutLabel_ == nullptr) return;
  const QString text = gainReadoutText();
  gainReadoutLabel_->setText(text);
  gainReadoutLabel_->setVisible(!text.isEmpty());
}

// THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2): the bank articulation the selected instrument's sample
// resolves to. For the grouped N64 model (instrumentLayout) `instrument.samples.front()` is the first
// articulation of that source instrument; the flat model's is the same. Every region of a compact instrument
// shares its vibrato (the oscillator is a property of the instrument record), so the first row answers.
void InstrumentPanel::refreshVibratoSection() {
  if (vibratoBlock_ == nullptr || vibratoRate_ == nullptr || vibratoDepth_ == nullptr ||
      vibratoDelay_ == nullptr) {
    return;
  }
  const bool hasInstrument = instrumentRow_ >= 0 &&
                             instrumentRow_ < static_cast<int>(model_.instruments.size());
  if (bank_ == nullptr || !hasInstrument) {
    vibratoBlock_->setVisible(false);
    return;
  }
  const auto& instrument = model_.instruments[static_cast<std::size_t>(instrumentRow_)];
  std::size_t articulation = bank_->articulationForProgram(instrument.program);
  if (!instrument.samples.empty() && instrument.samples.front() >= 0 &&
      static_cast<std::size_t>(instrument.samples.front()) < bank_->articulations.size()) {
    articulation = static_cast<std::size_t>(instrument.samples.front());
  }
  if (articulation >= bank_->articulations.size()) {
    vibratoBlock_->setVisible(false);
    return;
  }
  const akseq::play::AkaoArticulation& art = bank_->articulations[articulation];
  const bool present = art.instrumentVibratoRateHz > 0.0 || art.instrumentVibratoDepthCents > 0.0;
  vibratoBlock_->setVisible(present);
  if (!present) return;
  const bool wasLoading = loading_;
  loading_ = true;
  vibratoRate_->setValue(art.instrumentVibratoRateHz);
  vibratoDepth_->setValue(art.instrumentVibratoDepthCents);
  vibratoDelay_->setValue(art.instrumentVibratoDelaySeconds);
  loading_ = wasLoading;
}

QString InstrumentPanel::vibratoSummary() const {
  if (vibratoBlock_ == nullptr || !vibratoBlock_->isVisibleTo(const_cast<InstrumentPanel*>(this))) {
    return QStringLiteral("vibrato: none for this instrument");
  }
  return QStringLiteral("vibrato: rate=%1 Hz depth=%2 cents-p-p delay=%3 s")
      .arg(vibratoRate_ != nullptr ? vibratoRate_->value() : 0.0, 0, 'f', 2)
      .arg(vibratoDepth_ != nullptr ? vibratoDepth_->value() : 0.0, 0, 'f', 2)
      .arg(vibratoDelay_ != nullptr ? vibratoDelay_->value() : 0.0, 0, 'f', 3);
}

void InstrumentPanel::updateSummary() {
  // THE COUNT COMES FROM THE SAME DERIVATION THE LIST IS BUILT FROM, so a heading cannot describe a list
  // other than the one on screen. It described 128 FF7 instruments above 22 FF4 rows for exactly one build.
  const int shown = tab_ == 0 ? static_cast<int>(listedPrograms().size())
                              : static_cast<int>(model_.samples.size());
  // The same two words `rebuildList` headed the list with, from the same construction — the heading is
  // re-set here whenever a field commits, so it must not drift from the one the list was built with.
  heading_->setText(listHeading(shown));
  // THE PER-INSTRUMENT GAIN READOUT FOLLOWS THE SAME SELECTION as the heading and the field block.
  updateGainReadout();
}

QString InstrumentPanel::listHeading(int shown) const {
  // ONE CONSTRUCTION for the two writers (`rebuildList`, `updateSummary`). The `dirty_` mark is part of the
  // heading only on the Instruments tab, which is where the list it describes lives.
  QString text = QStringLiteral("  %1 (%2)")
                     .arg(QString::fromStdString(
                         akseq::loc::tr(tab_ == 0 ? "app.tab.instruments" : "app.tab.samples")))
                     .arg(shown);
  // THE SOURCE SCHEME, when the caller's model carries one: the N64 document's rows are "N64 program N" /
  // "Drum K", and those numbers need the sentence that says what they are.
  if (!headingNote_.isEmpty()) {
    text += QStringLiteral("  ·  %1").arg(headingNote_);
  }
  if (tab_ == 0 && dirty_) {
    text += QStringLiteral("  •");
  }
  return text;
}

QString InstrumentPanel::summary() const {
  // THE LAYOUT, READ BACK. The 2026-10-18 rework is a set of claims about ARRANGEMENT and about ABSENCE,
  // and neither a compiler nor a screenshot answers them: this line carries the coordinates that do.
  //
  //   * the KEYBOARD is ABOVE the KEY MAP, and the map above the SAMPLE VIEW (the user moved the keyboard
  //     above the map and the old envelope pane between them is gone);
  //   * the KEY MAP is a list of horizontal STRIPS (`stripRows`, a real height each) with an ENVELOPE
  //     PREVIEW beside it (`previewPoints`, `previewX > stripsX`);
  //   * the EFFECT DESTINATIONS section is NOT in the body: its heading appears nowhere in the pane, and
  //     the modal it moved to is a button beside the TYPE switch;
  //   * the old ENVELOPE PANE is gone: its heading (`pane.envelope`) appears nowhere;
  //   * the driver report is read from the RUNNING driver's profile, the same one the modal opens on.
  const QWidget* details = keyMapSection_ != nullptr ? keyMapSection_->parentWidget() : nullptr;
  const int fieldY =
      (form_ != nullptr && details != nullptr) ? form_->mapTo(details, QPoint(0, 0)).y() : -1;
  const int keyboardY = keyboard_ != nullptr ? keyboard_->y() : -1;
  const int keyMapY = keyMapSection_ != nullptr ? keyMapSection_->y() : -1;
  const int sampleViewY = sampleView_ != nullptr ? sampleView_->y() : -1;
  // THE STACK CHECK IS ABOUT WHAT IS ON SCREEN. The sample view lives on the SAMPLES tab only, so on the
  // Instruments tab it is hidden at a stale y — comparing that y produced "FAIL: panes out of order" for a
  // correct layout (the --selftest-ui report, 2026-10-18). The claim that matters is: keyboard above key map
  // on this tab, and the sample view below the map whenever it is the visible pane.
  const bool sampleViewShown = sampleView_ != nullptr && sampleView_->isVisibleTo(this);
  const bool stackOrdered = keyboardY >= 0 && keyMapY > keyboardY &&
                            (!sampleViewShown || sampleViewY > keyMapY);

  const int formX = form_ != nullptr ? form_->x() : -1;
  const int typeX = typeBlock_ != nullptr ? typeBlock_->x() : -1;
  const int switchStates =
      (kindMelodic_ != nullptr ? 1 : 0) + (kindDrum_ != nullptr ? 1 : 0);

  // THE SECTIONS THAT WERE REMOVED. Searched rather than asserted: a label carrying one of these headings
  // would mean the section is still on screen somewhere in this pane.
  int assignedSections = 0;
  int detailSections = 0;
  int envelopeSections = 0;
  int destinationSections = 0;
  const QString assignedHeading =
      QString::fromStdString(akseq::loc::tr("instrument.samples")).trimmed();
  const QString detailHeading = QString::fromStdString(akseq::loc::tr("pane.details")).trimmed();
  const QString envelopeHeading = QString::fromStdString(akseq::loc::tr("pane.envelope")).trimmed();
  const QString destinationHeading =
      QString::fromStdString(akseq::loc::tr("instrument.dest.heading")).trimmed();
  for (const QLabel* label : findChildren<QLabel*>()) {
    const QString text = label->text().trimmed();
    if (text == assignedHeading) {
      ++assignedSections;
    } else if (text == detailHeading) {
      ++detailSections;
    } else if (text == envelopeHeading) {
      ++envelopeSections;
    } else if (text == destinationHeading) {
      ++destinationSections;
    }
  }

  // HOW MANY GM PATCHES ARE ASSIGNED. The user's report was "Why are the GM values empty?" — and "empty" is a
  // count, not an adjective: -1 means unassigned, so this number is the one that says whether the file was read.
  int gmAssigned = 0;
  for (const auto& sample : model_.samples) {
    if (sample.generalMidiPatch >= 0) ++gmAssigned;
  }

  // THE STRIPS AND THE PREVIEW, READ BACK. Both x values are relative to `keyMapBody_` (the strips host is
  // its first child, the preview column its second), so `previewX > stripsX` is the claim "the preview is
  // to the RIGHT of the strips"; `stripHeight` proves the rows are real controls rather than empty rows.
  //
  // THE CLAIM ONLY EXISTS WHEN THERE IS A KEY MAP. An FF7 instrument has none - the pane hides `keyMapBody_`
  // and shows the ADD REGION hint instead (docs/81, `instrument-ff7.png`) - so there are no strips and no
  // preview to place. The first version of this line compared two hidden widgets' x values and printed
  // "FAIL: preview not right of strips" for every FF7 song, which made `--selftest-ui` red under
  // `tools\verify_checks.ps1`'s default FF7 song; the round verified with an FF8 document, where a map
  // exists, so the default invocation was never looked at. It is asserted whenever a map exists, and
  // reported as a NOTE (which `--selftest-ui` does not count as a failure) otherwise.
  const bool hasKeyMap = keyMapBody_ != nullptr && keyMapBody_->isVisibleTo(this);
  const QWidget* stripsHost =
      keyMapBody_ != nullptr && keyMapBody_->layout() != nullptr
          ? keyMapBody_->layout()->itemAt(0)->widget()
          : nullptr;
  const int stripsX = stripsHost != nullptr ? stripsHost->x() : -1;
  const int previewX = previewColumn_ != nullptr ? previewColumn_->x() : -1;
  const bool previewRightOfStrips = hasKeyMap && stripsX >= 0 && previewX > stripsX;
  const int stripRows = static_cast<int>(stripWidgets_.size());
  const int stripHeight = stripRows > 0 ? stripWidgets_.front()->height() : 0;
  const int previewPoints = envelopePreview_ != nullptr ? envelopePreview_->pointCount() : 0;

  const auto plan = akseq::config::planInstrumentEffects(runningProfile(), currentKind());
  const QString destFirstStorage =
      QString::fromStdString(akseq::loc::tr(akseq::config::effectStorageNameKey(
          plan[0].method.storage)));

  return QStringLiteral(
             "instruments=%1 samples=%2 tab=%3 dirty=%4"
             "  listColW=%5 panelListShown=%6"
             "  fieldsX=%7 typeX=%8 typeLabel=\"%9\" switchStates=%10 typeRightOfFields=%11"
             "  destinationsButton=%12"
             "  stackY: fields=%13 keyboard=%14 keymap=%15 sampleView=%16 order=%17"
             "  keymap: stripsX=%18 previewX=%19 stripRows=%20 stripHeight=%21 selectedRow=%22"
             "  preview: points=%23 hasCurve=%24 previewX=%25"
             "  dest: driver=\"%26\" targetDrivers=%27 rows=%28 firstStorage=\"%29\" application=%30"
             "  gmAssigned=%31/%32 gmJson=%33 cornersEmpty: nameField=%34/4"
             "  removedSections: assignedSamples=%35 sampleDetails=%36 envelopePane=%37"
             " destSection=%38 previewRightOfStrips=%39"
             " listRows=%40 programs=%41 heading=\"%42\""
             " gain=\"%43\" vibrato=\"%44\"")
      .arg(model_.instruments.size())
      .arg(model_.samples.size())
      .arg(tab_ == 0 ? QStringLiteral("instruments") : QStringLiteral("samples"))
      .arg(dirty_ ? 1 : 0)
      .arg(listColumn_ != nullptr ? listColumn_->width() : 0)
      // HIDDEN is a state this panel sets, so it is read with isVisibleTo: isVisible() is false whenever an
      // ancestor is hidden too, which would make "the list column is gone on the Samples tab" and "the whole
      // panel is not shown" indistinguishable.
      .arg(listColumn_ != nullptr && listColumn_->isVisibleTo(this) ? 1 : 0)
      .arg(formX)
      .arg(typeX)
      .arg(typeLabel_ != nullptr ? typeLabel_->text() : QString())
      .arg(switchStates)
      .arg(typeX > formX && typeX >= 0 ? 1 : 0)
      .arg(destinationsButton_ != nullptr && destinationsButton_->isVisibleTo(this) ? 1 : 0)
      .arg(fieldY)
      .arg(keyboardY)
      .arg(keyMapY)
      .arg(sampleViewY)
      .arg(stackOrdered ? QStringLiteral("PASS: keyboard<keymap<sampleView")
                        : QStringLiteral("FAIL: panes out of order"))
      .arg(stripsX)
      .arg(previewX)
      .arg(stripRows)
      .arg(stripHeight)
      .arg(mapSelectedRow_)
      .arg(previewPoints)
      .arg(envelopePreview_ != nullptr && envelopePreview_->hasCurve() ? 1 : 0)
      .arg(previewX)
      .arg(runningDriverId())
      .arg(static_cast<int>(akseq::config::drivers().size()))
      .arg(akseq::config::kInstrumentEffectCount)
      .arg(destFirstStorage)
      .arg(applicationName())
      .arg(gmAssigned)
      .arg(model_.samples.size())
      .arg(jsonStatus_.isEmpty() ? QStringLiteral("(not offered)") : jsonStatus_)
      .arg(cornerEmptyCount(name_))
      .arg(assignedSections)
      .arg(detailSections)
      .arg(envelopeSections)
      .arg(destinationSections)
      .arg(!hasKeyMap ? QStringLiteral("NOTE: no key map, nothing to place")
                      : (previewRightOfStrips
                             ? QStringLiteral("PASS: strips then preview")
                             : QStringLiteral("FAIL: preview not right of strips")))
      // THE LIST A USER ACTUALLY SEES, as facts: the list widget's row count, the program list the rebuild
      // used, and the heading text (which carries the count). Without them a report can say
      // "instruments=N" while the visible list is empty and neither number says which of the two is real;
      // they also made the NDS key-map change checkable (the report's `previewRightOfStrips` moved from the
      // "no key map" note to PASS when the source regions landed).
      .arg(list_ != nullptr ? list_->count() : -1)
      .arg(static_cast<int>(listedPrograms().size()))
      .arg(heading_ != nullptr ? heading_->text() : QString())
      // THE FF4 PER-INSTRUMENT GAIN READOUT, as the label shows it (empty for every other bank). A headless
      // check can therefore prove the sentence is built from the bank's own measured rate.
      .arg(gainReadoutText())
      // THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2), as the new strip shows it: none for an instrument
      // without one, else rate / depth / delay read back from the spin boxes.
      .arg(vibratoSummary());
}

}  // namespace akseq::ui
