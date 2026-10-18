#include "instrument_panel.h"

#include "akseq/codec/akao/akao_instrument_bake.h"  // canBakeFor — the APPLICATION sentence's middle case
#include "akseq/config/driver.h"                    // the TARGET DRIVER picker lists every registered driver
#include "akseq/loc/loc.h"  // akseq::loc::tr — every user-visible word in this pane comes from the catalog

#include <QComboBox>
#include <QEvent>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QToolButton>
#include <QValidator>
#include <QPainter>
#include <QSet>
#include <QVBoxLayout>
#include <QtGlobal>

#include <algorithm>
#include <cstdio>
#include <string>

namespace akseq::ui {

namespace {
// The instrument list is the body's left column. Wide enough for "000  Sine Wave Mid" and room for
// longer instrument names; at 260px the keyboard still keeps plenty of room.
constexpr int kListColumnWidth = 260;
// THE NAME / SOURCE FIELDS' FLOOR. The user: "The source and name fields are far too short." They were sized
// to their own hint (~150px) whatever the pane did; this is a width a real instrument name fits in, and
// `ExpandingFieldsGrow` lets them take more when the pane has it.
constexpr int kFieldMinWidth = 320;

// THE SAME CORNER TEST the envelope pane applies to its knobs, applied here to a control that is SUPPOSED to
// be a box: how many of the widget's four bounding-box corners differ from the colour at its own centre. The
// pair is the point — a measurement that cannot tell a box from no box is not evidence, so the report carries
// this positive control beside `knobCornersEmpty`.
//
// READ IT FOR WHAT IT IS: the comparison is against the control's CENTRE, so this control is only meaningful
// while the field is EMPTY, which it is in the report's state (instrument 0 has no name). The envelope pane's
// own number needs no such caveat, because a round knob paints nothing in its corners by construction.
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

// ---- THE KEY MAP'S CELL VALUES -------------------------------------------------------------------
//
// The table's ten columns, for both kinds. The count is fixed by the standard: a melodic region and a
// drum record carry the same number of editable fields (docs/79 sections 79.2-79.4); only two of the
// columns mean different fields in the two tables (LOW/HIGH keys versus KEY and REL UNITY).
constexpr int kMapColumnCount = 10;
// The header/row heights the two tables are sized from, so a table's height fits its own contents
// instead of taking whatever the scroll area's layout gives it (which clipped the old panes).
constexpr int kTableHeaderHeight = 26;
constexpr int kTableRowHeight = 30;

// ---- THE KEY MAP'S CELL SIZE ---------------------------------------------------------------------
//
// MEASURED FROM A SCREENSHOT, NOT GUESSED. The cells were a fixed 60px while this pane's generic
// `QSpinBox` stylesheet rule gives them `padding: 2px 8px`; with the two spin sub-control buttons that
// left the value text a 2-4px sliver, so every cell showed only its arrows. The cells therefore get
// their own objectName (`mapSpin`, a narrower padding rule) AND a width measured from the font: the
// widest value a spin box can hold here is three digits ("255"), and 56px covers the sub-control
// buttons, frame and padding around it. A larger display font then widens the cells instead of clipping
// the number.
constexpr int kMapSpinMinWidth = 88;
constexpr int kMapHeaderPad = 24;
// How many map rows the table's own viewport shows before it scrolls internally. It showed ~4 once the
// horizontal scroll bar took a row's height, which is what made the table look cut off; the OUTER detail
// scroll still owns the whole pane's overflow (the table is one widget in it).
constexpr int kMapVisibleRows = 5;

int mapCellMinimumWidth(const QWidget* widget) {
  if (widget == nullptr) return kMapSpinMinWidth;
  const QFontMetrics metrics(widget->font());
  return std::max(kMapSpinMinWidth, metrics.horizontalAdvance(QStringLiteral("255")) + 56);
}

int clampTo(int value, int minimum, int maximum) {
  return value < minimum ? minimum : (value > maximum ? maximum : value);
}

// 0/3/5/7 ARE THE ONLY SUSTAIN-MODE VALUES THE DRIVER HAS (docs/79 section 79.3: two ADSR2 bits, four
// combinations). The cell counts 0..3 and DISPLAYS the driver's own numbers, so the column reads as the
// format's values rather than as an index into a private list.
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

// A SUSTAIN-MODE CELL. A plain 0..7 QSpinBox would offer three values the driver does not have; this one
// counts 0..3 and renders 0/3/5/7, so what the user reads is the value the model and the driver use.
class SustainModeSpinBox : public QSpinBox {
 public:
  explicit SustainModeSpinBox(QWidget* parent) : QSpinBox(parent) { setRange(0, 3); }

  [[nodiscard]] int mode() const { return sustainModeFromIndex(value()); }
  void setMode(int mode) { setValue(sustainModeIndex(mode)); }

 protected:
  [[nodiscard]] QString textFromValue(int value) const override {
    return QString::number(sustainModeFromIndex(value));
  }
  [[nodiscard]] int valueFromText(const QString& text) const override {
    const int wanted = text.trimmed().toInt();
    for (int index = 0; index < 4; ++index) {
      if (sustainModeFromIndex(index) == wanted) return index;
    }
    return value();
  }
  [[nodiscard]] QValidator::State validate(QString& input, int& pos) const override {
    Q_UNUSED(pos);
    const QString trimmed = input.trimmed();
    if (trimmed.isEmpty()) return QValidator::Intermediate;
    bool ok = false;
    const int wanted = trimmed.toInt(&ok);
    if (!ok) return QValidator::Invalid;
    for (int index = 0; index < 4; ++index) {
      if (sustainModeFromIndex(index) == wanted) return QValidator::Acceptable;
    }
    return QValidator::Invalid;
  }
};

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
  detailScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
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
  auto* formLayout = new QFormLayout(form_);
  formLayout->setContentsMargins(0, 0, 0, 0);
  formLayout->setSpacing(metrics::kPadSmall);
  formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
  // THE FIELDS GROW, THEY DO NOT SIZE TO THEIR HINT. The user: "The source and name fields are far too short."
  // `FieldsStayAtSizeHint` gave them their own ~150px hint whatever the pane did, so a name as long as
  // "2a Opening ~ Bombing Mission" could not be read while it was being typed. The block has slack beside the
  // Type switch and nothing else wants it, so the fields take it.
  formLayout->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  name_ = new QLineEdit(form_);
  source_ = new QLineEdit(form_);
  name_->setMinimumWidth(kFieldMinWidth);
  source_->setMinimumWidth(kFieldMinWidth);
  gmPatch_ = new QSpinBox(form_);
  // -1 is "not assigned", which is a real state and must be representable: an unsigned field would
  // silently turn it into 0, and 0 is a real GM patch (Acoustic Grand Piano).
  gmPatch_->setRange(-1, 127);
  gmPatch_->setSpecialValueText(QStringLiteral("—"));
  gmPatch_->setFixedWidth(80);

  // THE KIT PIECE FIELD. A drum's number is a GM PERCUSSION NOTE (35..81) while a melodic
  // instrument's is a PROGRAM (0..127), and the same integer means different things in the two
  // spaces -- 46 is Orchestral Harp and also Open Hi-Hat. So the note gets its own control rather
  // than being typed into the patch field, which is where the user's FF5 notes had to live when
  // there was nowhere else for them. 0 renders as "—" for the same reason -1 does on the patch:
  // "no particular piece" is a real state and must not read as note zero, which does not exist
  // (GM's percussive notes start at 35).
  gmDrumNote_ = new QSpinBox(form_);
  gmDrumNote_->setRange(akseq::config::kDrumNoteAny, akseq::config::kDrumNoteMax);
  gmDrumNote_->setSpecialValueText(QStringLiteral("—"));
  gmDrumNote_->setFixedWidth(80);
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
  sourceLabel_ = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.source")), form_);
  sourceLabel_->setObjectName(QStringLiteral("formLabel"));
  gmLabel_ = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.gmpatch")), form_);
  gmLabel_->setObjectName(QStringLiteral("formLabel"));
  gmDrumNoteLabel_ = new QLabel(QString::fromStdString(akseq::loc::tr("instrument.gmdrumnote")), form_);
  gmDrumNoteLabel_->setObjectName(QStringLiteral("formLabel"));
  formLayout->addRow(nameLabel_, name_);
  formLayout->addRow(sourceLabel_, source_);
  formLayout->addRow(gmLabel_, gmPatch_);
  formLayout->addRow(gmDrumNoteLabel_, gmDrumNote_);
  // The form takes the slack (stretch 1); the switch stays its own width at the far right.
  fieldRowLayout->addWidget(form_, 1, Qt::AlignTop);

  // The slack between the two halves belongs BETWEEN them: the block reads as fields on the left and one
  // switch on the right, which is what "put Kind and its switch on the right side" asks for.
  fieldRowLayout->addStretch(1);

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
  // able to read which one the instrument is labelled as. Both are checkable and exclusive, so the widget
  // cannot show neither or both.
  kindMelodic_ = new QToolButton(typeBlock_);
  kindMelodic_->setText(QString::fromStdString(akseq::loc::tr("instrument.kind.melodic")));
  kindMelodic_->setCheckable(true);
  kindMelodic_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.kind.set.melodic")));
  kindDrum_ = new QToolButton(typeBlock_);
  kindDrum_->setText(QString::fromStdString(akseq::loc::tr("instrument.kind.drum")));
  kindDrum_->setCheckable(true);
  kindDrum_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.kind.set.drum")));
  switchRow->addWidget(kindMelodic_);
  switchRow->addWidget(kindDrum_);
  typeColumn->addLayout(switchRow);
  fieldRowLayout->addWidget(typeBlock_, 0, Qt::AlignTop);

  detailColumn->addWidget(fieldRow);

  // The switch commits through the SAME path the text fields use, so a click and an Enter cannot leave the
  // model and the widgets describing different states — the failure this project has hit before, of one
  // control having two implementations.
  connect(kindMelodic_, &QToolButton::clicked, this, &InstrumentPanel::commitFields);
  connect(kindDrum_, &QToolButton::clicked, this, &InstrumentPanel::commitFields);

  // ---- 2. THE KEY MAP: the key-split REGIONS or the per-key DRUM RECORDS this instrument carries.
  //
  // FF8/FF9 instruments carry one or the other (docs/79 sections 79.2-79.4); an FF4-FF7 instrument
  // usually carries neither, and the section then shows a hint sentence instead of an empty grid — an
  // empty table reads as broken, while the hint says the assigned samples cover the whole keyboard.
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
  // THE BUTTONS SIT ON THE HEADING'S LINE. Left to the box layout they take the row's full height, and a
  // QToolButton with this pane's 5px padding beside a 13px bold heading read as its own taller row. Fixed
  // vertically and centred on the heading, so a font change moves them with the words rather than off them.
  mapAdd_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  mapRemove_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  mapHeaderRow->addWidget(keyMapHeading_, 0, Qt::AlignVCenter);
  mapHeaderRow->addWidget(keyMapKind_, 0, Qt::AlignVCenter);
  mapHeaderRow->addStretch(1);
  mapHeaderRow->addWidget(mapAdd_, 0, Qt::AlignVCenter);
  mapHeaderRow->addWidget(mapRemove_, 0, Qt::AlignVCenter);
  keyMapColumn->addLayout(mapHeaderRow);
  connect(mapAdd_, &QToolButton::clicked, this, &InstrumentPanel::onAddMapRow);
  connect(mapRemove_, &QToolButton::clicked, this, &InstrumentPanel::onRemoveMapRow);

  mapTable_ = new QTableWidget(keyMapSection_);
  mapTable_->setObjectName(QStringLiteral("instrumentMapTable"));
  mapTable_->setColumnCount(kMapColumnCount);
  mapTable_->setRowCount(0);
  // THE TABLE IS A GRID OF CONTROLS, NOT A SPREADSHEET: every value is a QSpinBox cell widget, so item
  // editing is off, there is no alternating stripe, one row is selected at a time, and the columns are
  // given explicit widths by applyMapColumnWidths (each wide enough for the spin box it holds).
  mapTable_->setAlternatingRowColors(false);
  mapTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  mapTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  mapTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  mapTable_->verticalHeader()->setVisible(false);
  mapTable_->verticalHeader()->setDefaultSectionSize(kTableRowHeight);
  mapTable_->horizontalHeader()->setFixedHeight(kTableHeaderHeight);
  // THE COLUMN WIDTHS ARE SET EXPLICITLY (applyMapColumnWidths), not sized to contents: with cell widgets
  // the view's content hint is the empty item's, which would shrink a column below the spin box it holds.
  // The last column is NOT stretched: a stretched last section became a wide empty cell with its number
  // stranded at the far right (screenshot 2026-10-18), and every column here is already wide enough for
  // the widest value, so the widths are uniform and the table simply leaves its leftover space outside
  // the last column.
  mapTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
  mapTable_->horizontalHeader()->setStretchLastSection(false);
  mapTable_->horizontalHeader()->setHighlightSections(false);
  mapTable_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  // The horizontal scroll bar is part of this height: when the ten columns need it, it takes a row's
  // worth of viewport, which is what clipped the fifth row to ~4.
  mapTable_->setMinimumHeight(kTableHeaderHeight + kTableRowHeight * kMapVisibleRows +
                              metrics::kScrollBarThickness + 10);
  mapTable_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  keyMapColumn->addWidget(mapTable_);

  keyMapHint_ = new QLabel(keyMapSection_);
  keyMapHint_->setObjectName(QStringLiteral("mapHint"));
  keyMapHint_->setWordWrap(true);
  keyMapHint_->setContentsMargins(0, metrics::kPadSmall, 0, metrics::kPadSmall);
  keyMapColumn->addWidget(keyMapHint_);
  detailColumn->addWidget(keyMapSection_);

  // ---- 3. EFFECT DESTINATIONS: where the selected TARGET driver stores each of the eight effects.
  //
  // The OUTPUT DRIVER line is the driver this build plays (the shell's fact, set by `setOutputDriverId`);
  // the TARGET DRIVER picker is the comparison tool — every registered driver's capability profile can
  // be read here without changing the running driver. The sentence under the table says what THIS build
  // would do with the values for the selected target; there is deliberately no bake button, because the
  // bake belongs to the FF8/FF9 importers, which own the note-to-record knowledge and the stream.
  destSection_ = new QWidget(details);
  auto* destColumn = new QVBoxLayout(destSection_);
  destColumn->setContentsMargins(metrics::kPad, metrics::kPadSmall, metrics::kPad, metrics::kPad);
  destColumn->setSpacing(metrics::kPadSmall);

  auto* destHeaderRow = new QHBoxLayout();
  destHeaderRow->setContentsMargins(0, 0, 0, 0);
  destHeaderRow->setSpacing(metrics::kPad);
  destHeading_ = new QLabel(destSection_);
  destHeading_->setObjectName(QStringLiteral("panelHeader"));
  destHeaderRow->addWidget(destHeading_);
  destHeaderRow->addStretch(1);
  destDriverLabel_ = new QLabel(destSection_);
  destDriverLabel_->setObjectName(QStringLiteral("formLabel"));
  destDriverValue_ = new QLabel(destSection_);
  destHeaderRow->addWidget(destDriverLabel_);
  destHeaderRow->addWidget(destDriverValue_);
  destColumn->addLayout(destHeaderRow);

  auto* destTargetRow = new QHBoxLayout();
  destTargetRow->setContentsMargins(0, 0, 0, 0);
  destTargetRow->setSpacing(metrics::kPadSmall);
  destTargetLabel_ = new QLabel(destSection_);
  destTargetLabel_->setObjectName(QStringLiteral("formLabel"));
  destTarget_ = new QComboBox(destSection_);
  destTarget_->setObjectName(QStringLiteral("targetDriverCombo"));
  destTargetRow->addWidget(destTargetLabel_);
  destTargetRow->addWidget(destTarget_);
  destTargetRow->addStretch(1);
  destColumn->addLayout(destTargetRow);

  destTable_ = new QTableWidget(destSection_);
  destTable_->setObjectName(QStringLiteral("effectDestTable"));
  destTable_->setColumnCount(3);
  destTable_->setRowCount(akseq::config::kInstrumentEffectCount);
  destTable_->setAlternatingRowColors(false);
  destTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  destTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  destTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  destTable_->verticalHeader()->setVisible(false);
  destTable_->verticalHeader()->setDefaultSectionSize(kTableRowHeight);
  destTable_->horizontalHeader()->setFixedHeight(kTableHeaderHeight);
  destTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  destTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  destTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
  destTable_->horizontalHeader()->setStretchLastSection(false);
  destTable_->horizontalHeader()->setHighlightSections(false);
  destTable_->setFixedHeight(kTableHeaderHeight +
                             kTableRowHeight * akseq::config::kInstrumentEffectCount + 4);
  destColumn->addWidget(destTable_);

  destApplication_ = new QLabel(destSection_);
  destApplication_->setObjectName(QStringLiteral("applicationLine"));
  destApplication_->setWordWrap(true);
  destColumn->addWidget(destApplication_);
  detailColumn->addWidget(destSection_);

  // THE PICKER: every registered driver, with its stable id as the item's data so the selection can be
  // mapped back to a profile no matter how the title is translated at the moment.
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    destTarget_->addItem(QString::fromStdString(akseq::loc::tr(driver.title)),
                         QString::fromUtf8(driver.id.data(), static_cast<int>(driver.id.size())));
  }
  // CONNECTED AFTER THE ITEMS EXIST: addItem() changes the current index while the first item lands, and
  // a handler running during construction would read half-built widgets.
  connect(destTarget_, &QComboBox::currentIndexChanged, this, [this](int) {
    rebuildDestTable();
    updateApplicationLine();
    updateSummary();
  });

  // ---- 4. THE SAMPLE VIEW, AT THE TOP OF THE STACK. The user: "Sample View, please put the sample view
  // section at the top" — a later instruction than docs/19 item 2's "move the envelope to the top", so it
  // wins, and the envelope and keyboard follow below in their own order. It owns the sample list in its own
  // right-hand column and the metadata under the waveform.
  //
  // ⚠ THERE IS EXACTLY ONE EnvelopePane, AND IT IS BUILT BELOW. An earlier round left this block creating one
  // here as well ("the envelope at the top of the stack") and the reorder added a second: the first stayed a
  // child of `details`, kept being laid out and PAINTED at the top of the pane, and `envelope_` pointed at the
  // second — so the screen showed two envelopes, one of them overlapping the Name/Source fields and the other
  // the one that responded to a selection. A screenshot caught it; the report could not, because every number
  // it reads is read through the pointer, which was the live one.
  sampleView_ = new SampleViewPane(theme_, details);
  sampleView_->setVisible(false);
  connect(sampleView_, &SampleViewPane::sampleSelected, this, [this](int id) {
    // The user clicked a sample in the list. The pane has already shown its waveform; what follows from the
    // click is the sample the KEYBOARD numbers its keys with, and the envelope beside it.
    panelSample_ = id;
    pushKeyboardAssignments();
    if (bank_ != nullptr && id >= 0 && id < static_cast<int>(bank_->articulationCount())) {
      envelope_->setArticulation(&bank_->articulations[static_cast<std::size_t>(id)], id);
    } else {
      envelope_->clear();
    }
    if (tab_ == 1) showSample(id);
    updateSummary();
  });
  detailColumn->addWidget(sampleView_);
  // THE LOOP-START EDIT, PASSED UP RATHER THAN APPLIED. This panel holds a const view of the bank and the
  // shell owns it, so the panel reports the intent and the shell does the edit -- the same split the pane
  // documents, kept in one direction so there is exactly one writer to the bank.
  connect(sampleView_, &SampleViewPane::loopStartEdited, this, [this](int id, int block) {
    emit sampleLoopStartEdited(id, block);
  });

  // ---- 5. THE ENVELOPE, below the sample view.
  envelope_ = new EnvelopePane(theme_, details);
  detailColumn->addWidget(envelope_);

  // ---- 6. THE KEYBOARD, below the envelope.
  keyboard_ = new KeyboardPane(theme_, details);
  connect(keyboard_, &KeyboardPane::keyPressed, this, [this](int key, int velocity) {
    emit statusMessage(QString::fromStdString(
        akseq::loc::tr("keyboard.pressed",
                       {{"key", std::to_string(key)}, {"velocity", std::to_string(velocity)}})));
    const int sampleId =
        (keyboard_->sampleForKey(key) >= 0) ? keyboard_->sampleForKey(key) : panelSample_;
    if (sampleId >= 0 && envelope_ != nullptr) {
      emit auditionRequested(sampleId, key, velocity, envelope_->fields());
    }
  });
  connect(keyboard_, &KeyboardPane::keyReleased, this, [this](int key) {
    Q_UNUSED(key);
    emit auditionStopped();
  });
  detailColumn->addWidget(keyboard_);
  detailScroll->setWidget(details);

  // Every field commits on losing focus or on Enter. Committing per keystroke would fill the manifest's
  // dirty state with half-typed names and make "has the user changed anything" meaningless.
  connect(name_, &QLineEdit::editingFinished, this, &InstrumentPanel::commitFields);
  connect(source_, &QLineEdit::editingFinished, this, &InstrumentPanel::commitFields);
  connect(gmPatch_, &QSpinBox::editingFinished, this, &InstrumentPanel::commitFields);
  connect(gmDrumNote_, &QSpinBox::editingFinished, this, &InstrumentPanel::commitFields);

  connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
    if (row < 0 || loading_) return;
    // The panel's own list is the INSTRUMENT list: on the Samples tab it is not shown, because the sample
    // list lives in the sample view's left column (docs/19 item 4).
    if (tab_ == 0) showInstrument(row);
  });

  // THE STANDARD SECTIONS START ON THE DEFAULT DRIVER. The OUTPUT DRIVER line says "(unknown driver)"
  // until the shell calls `setOutputDriverId`, while the TARGET DRIVER picker starts on the default
  // profile so the destination table has an answer to show. The shell replaces both on song load, which
  // is what keeps the pane from guessing which stream is being written.
  selectTargetDriver(std::string(akseq::config::defaultDriver().id));
  updateDriverLine();
  rebuildKeyMapTable();
  rebuildDestTable();
  updateApplicationLine();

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
  if (envelope_ != nullptr) envelope_->setTheme(theme);
  if (keyboard_ != nullptr) keyboard_->setTheme(theme);
  if (sampleView_ != nullptr) sampleView_->setTheme(theme);
  setStyleSheet(QStringLiteral(
                    "QLabel { background: transparent; color: %1; }"
                    "QLabel#panelHeader { color: %2; font-weight: bold; font-size: " AKSEQ_QSS_PX_13 "; text-transform: uppercase; }"
                    "QLabel#formLabel { color: %1; font-weight: 600; font-size: " AKSEQ_QSS_PX_11 "; text-transform: uppercase; }"
                    "QListWidget { background: %3; color: %2; border-right: 1px solid %5; border-top: none; border-bottom: none; border-left: none; font-size: " AKSEQ_QSS_PX_12 "; selection-background-color: %6; selection-color: %9; outline: none; }"
                    "QListWidget::item { padding: 6px 12px; border-bottom: 1px solid rgba(255,255,255,0.04); color: %2; }"
                    "QListWidget::item:hover { background: %4; color: %9; }"
                    "QListWidget::item:selected, QListWidget::item:selected:active, QListWidget::item:selected:!active { background: %6; color: %9; font-weight: bold; }"
                    "QLineEdit { background: %4; color: %2; border: 1px solid %5; border-radius: 2px; padding: 4px 10px; min-height: 24px; font-size: " AKSEQ_QSS_PX_12 "; }"
                    "QLineEdit:focus { border: 1px solid %7; background: %4; color: %9; }"
                    "QSpinBox { background: %4; color: %2; border: 1px solid %5; border-radius: 2px; padding: 2px 8px; min-height: 24px; font-size: " AKSEQ_QSS_PX_12 "; }"
                    "QSpinBox:focus { border: 1px solid %7; background: %4; }"
                    // THE KEY MAP'S CELL SPIN BOXES GET A NARROWER PADDING. The generic rule above is right
                    // for the GM fields, whose text sits alone in a wide control; in a table cell the 8px
                    // side padding plus the two spin sub-control buttons left no room for the digits at all,
                    // so every cell showed only its arrows. The width comes from applyMapColumnWidths,
                    // measured from the font, so a larger display font widens the cell instead of clipping.
                    "QSpinBox#mapSpin { padding: 1px 2px; }"
                    "QToolButton { background: %8; color: %2; border: 1px solid %5; border-radius: 2px; padding: 5px 14px; font-weight: 600; font-size: " AKSEQ_QSS_PX_11 "; margin-right: 2px; }"
                    "QToolButton:hover { background: %6; color: %9; border-color: %7; }"
                    "QToolButton:checked { background: %7; color: %9; border: 1px solid %7; font-weight: bold; }"
                    // THE FF8/FF9 STANDARD'S CONTROLS. The target-driver picker and the two tables would
                    // otherwise fall back to Qt's light defaults inside this dark pane; every colour is a
                    // Theme token, so there is no literal here.
                    "QComboBox { background: %4; color: %2; border: 1px solid %5; border-radius: 2px; padding: 3px 8px; min-height: 22px; font-size: " AKSEQ_QSS_PX_12 "; }"
                    "QComboBox:focus { border: 1px solid %7; }"
                    "QComboBox::drop-down { border: none; width: 18px; }"
                    "QComboBox QAbstractItemView { background: %4; color: %2; border: 1px solid %5; selection-background-color: %6; selection-color: %9; }"
                    "QTableWidget { background: %3; color: %2; border: 1px solid %5; gridline-color: %5; font-size: " AKSEQ_QSS_PX_11 "; selection-background-color: %6; selection-color: %9; }"
                    "QTableWidget::item { padding: 2px 6px; color: %2; }"
                    "QTableWidget::item:selected { background: %6; color: %9; }"
                    "QHeaderView::section { background: %8; color: %1; border: none; border-bottom: 1px solid %5; border-right: 1px solid %5; padding: 3px 6px; font-size: " AKSEQ_QSS_PX_10 "; font-weight: 600; }"
                    "QTableCornerButton::section { background: %8; border: none; }")
                    .arg(theme_.textDim.name(),         // %1
                         theme_.textPrimary.name(),     // %2
                         theme_.paneBg.name(),          // %3
                         theme_.panelAltBg.name(),      // %4
                         theme_.border.name(),          // %5
                         theme_.controlBgHover.name(),  // %6
                         theme_.accent.name(),          // %7
                         theme_.controlBg.name(),       // %8
                         theme_.textOnAccent.name()));  // %9
  if (typeLabel_ != nullptr) typeLabel_->setFont(theme_.uiFont(-1, true));
  // THE KEY MAP'S CELL WIDTHS ARE MEASURED FROM THE FONT, and a theme change can change the stylesheet's
  // font size, so they are re-measured here rather than only when the table is rebuilt.
  applyMapColumnWidths();
  updateSummary();
}

void InstrumentPanel::setBank(const akseq::play::AkaoBank* bank,
                              const akseq::config::InstrumentNames& names) {
  bank_ = bank;
  // A BANK-DERIVED MODEL: the list describes the BANK's programs again (the FF7 catalogue or the
  // importing game's own names). `setSourceModel` is the other shape, and it sets this false's opposite.
  modelOwnsList_ = false;
  // BOTH panes that read hardware need the bank, and the waveform pane needs it before it can resolve
  // anything — the first version of this forgot to forward it and the pane reported "no bank parsed"
  // while the panel happily listed 99 samples. A pane with a dependency the parent holds has to be given
  // it in the same call that gives the parent its own.
  if (sampleView_ != nullptr) sampleView_->setBank(bank);
  const std::size_t count = bank == nullptr ? 0 : bank->articulationCount();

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
  akseq::config::InstrumentNames effective = names;
  if (bank != nullptr && !bank->articulationNames.empty()) {
    effective = akseq::config::InstrumentNames{};
    for (std::size_t i = 0; i < bank->articulationNames.size(); ++i) {
      if (!bank->articulationNames[i].empty()) {
        effective.set(static_cast<int>(i), bank->articulationNames[i]);
      }
    }
  }

  // ONE call builds the model, so the names.json migration cannot be half-applied: every name attaches
  // to the SAMPLE at its index, and each instrument then defaults to its single assigned sample's name.
  model_ = akseq::config::modelFromBank(count, effective);

  // The bank's own hardware numbers are copied into the sample records so a view can report them
  // without holding the bank — the same thing the Win32 shell did, for the same reason.
  if (bank != nullptr) {
    for (std::size_t i = 0; i < model_.samples.size() && i < count; ++i) {
      const auto& art = bank->articulations[i];
      auto& sample = model_.samples[i];
      sample.spuStart = art.spuStart;
      sample.spuLoop = art.spuLoop;
      sample.unityKey = art.unityKey;
      sample.fineTuneCents = art.fineTuneCents;
    }
  }

  dirty_ = false;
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
  rebuildKeyMapTable();
  rebuildDestTable();
  updateApplicationLine();
  updateSummary();
}

void InstrumentPanel::setSourceModel(const akseq::config::InstrumentModel& model) {
  // THE SHELL'S MODEL REPLACES OURS WHOLESALE. This is the FF8/FF9 import path: the song's REAL
  // instruments, translated from the importer's source set by shell.cpp, whose records the synthesized
  // bank's programs cannot describe. The panel owns its copy, exactly as it owns the bank-derived one.
  model_ = model;
  // THE MODEL OWNS THE LIST FROM HERE ON. The synthesized bank carries `articulationNames`, so letting
  // `bankCarriesNames()` answer would make the list describe the bank's PROGRAMS instead of the source
  // instruments this model was built from — the two are different records by construction.
  modelOwnsList_ = true;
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
  rebuildKeyMapTable();
  rebuildDestTable();
  updateApplicationLine();
  updateSummary();
}

void InstrumentPanel::applyInstrumentJson(const std::string& jsonText) {
  if (jsonText.empty()) {
    jsonStatus_ = QStringLiteral("(no file)");
    return;
  }
  std::string error;
  // Tolerant by design (core's own contract): a file with a few bad lines still applies the rest and reports
  // what it could not read, because a documentation file that half-loads is more useful than one that is
  // refused whole.
  const bool ok = akseq::config::loadInstrumentJson(jsonText, model_, &error);
  jsonStatus_ = ok ? QStringLiteral("applied") : QStringLiteral("refused");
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
  rebuildKeyMapTable();
  rebuildDestTable();
  updateApplicationLine();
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
  rebuildKeyMapTable();
  rebuildDestTable();
  updateApplicationLine();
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

void InstrumentPanel::pushSampleList() {
  if (sampleView_ == nullptr) return;
  std::vector<SampleViewPane::Entry> entries;
  entries.reserve(model_.samples.size());
  for (std::size_t i = 0; i < model_.samples.size(); ++i) {
    const auto& sample = model_.samples[i];
    const std::string name = displayedSampleName(bank_, i, sample.name);
    // The same row format the panel's own instrument list uses (a zero-padded id, then the name), so the
    // two lists read as one vocabulary rather than two.
    QString label = QStringLiteral("%1").arg(sample.id, 3, 10, QLatin1Char('0'));
    if (!name.empty()) label += QStringLiteral("  %1").arg(QString::fromStdString(name));
    // The hardware numbers travel as the row's TOOLTIP. They used to be a "Sample Details" block in this
    // pane (docs/19 item 5 removes it: "it's basically just a repeat of what's in the Samples tab"), but the
    // numbers themselves are read from the bank rather than inferred, so they stay reachable on hover.
    // Every WORD here is the catalog's own (`instrument.start`, `.loop`, `.unity`, `.finetune`,
    // `.gmbank`); only the layout, the hex formatting and the `cents` unit are code, because a catalog value
    // is ONE line (tools/locgen reads `key = text` line by line) and this readout is five.
    const QString tip =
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
    entries.push_back({sample.id, label, tip});
  }
  sampleView_->setSampleList(entries);
  // The highlighted row is the sample the pane has RESOLVED to show, which is the instrument's own sample
  // while an instrument is selected (docs/19 item 4).
  sampleView_->setSelectedSample(panelSample_);
}

void InstrumentPanel::pushKeyboardAssignments() {
  if (keyboard_ == nullptr) return;
  std::vector<KeyboardPane::KeyAssignment> ranges;
  if (panelSample_ >= 0) {
    // ONE SAMPLE, THE WHOLE KEYBOARD. docs/19 item 4: "in FF7 I'm not sure if you can use multiple samples
    // in an instrument outside of a drum. So we should just treat the sample assigned to the entire
    // keyboard." The type is a RANGE LIST rather than a bare id so FF8/9's per-key assignment drops in here
    // without a second pane API — and the UI for building those ranges is deliberately NOT built yet.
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

void InstrumentPanel::setTab(int tab) {
  if (tab_ == tab) return;
  tab_ = tab;
  // THE SAMPLE LIST IS NOT IN THIS PANEL'S LEFT COLUMN ANY MORE (docs/19 item 4). On the Samples tab the
  // list column would be a second copy of the list the sample view already shows in its own left column, so
  // it is hidden — and on the Instruments tab it is the instrument list, which is what that column is for.
  // `applyColumnVisibility` consults the LOADED state as well, so a tab change cannot bring the column back
  // while there is no song.
  applyColumnVisibility();
  if (typeBlock_ != nullptr) typeBlock_->setVisible(tab_ == 0);
  if (sampleView_ != nullptr) sampleView_->setVisible(tab_ == 1);
  // THE FF8/FF9 STANDARD'S TWO SECTIONS LIVE ON THE INSTRUMENTS TAB, exactly as the Type switch does.
  // They describe one instrument's map and one driver's capability table, which are instrument-tab facts;
  // on the Samples tab they would be describing a sample selection they do not follow.
  if (keyMapSection_ != nullptr) keyMapSection_->setVisible(tab_ == 0);
  if (destSection_ != nullptr) destSection_->setVisible(tab_ == 0);
  rebuildList();
  // The Samples tab opens on a sample rather than on nothing, for the reason recorded in `setBank`: this
  // tab's list belongs to the sample view, so it has no `setCurrentRow(0)` of its own to run.
  if (tab_ == 1 && currentSampleId_ < 0 && !model_.samples.empty()) {
    showSample(model_.samples.front().id);
  }
  updateMapButtons();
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
}

void InstrumentPanel::applyColumnVisibility() {
  // ONE function decides the two column visibilities, from the two facts that govern them. Called from
  // `setTab` and from `setLoadedState`, so neither can leave the pane in a state the other would not.
  if (listColumn_ != nullptr) listColumn_->setVisible(loaded_ && tab_ == 0);
}

void InstrumentPanel::rebuildList() {
  loading_ = true;
  list_->clear();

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
    // can check against the bank rather than a claim.
    heading_->setText(QStringLiteral("  %1 (%2)")
                          .arg(QString::fromStdString(akseq::loc::tr("app.tab.instruments")))
                          .arg(programs.size()));
    for (std::size_t rowIndex = 0; rowIndex < programs.size(); ++rowIndex) {
      const int program = programs[rowIndex];
      // THE NAME, IF THERE IS ONE. A blank list of bare numbers is unreadable — the earlier version
      // labelled a row with the number alone, so 128 rows all looked the same and the list said nothing.
      // The bank's name comes first when there is one; the model's own resolution (the instrument's name,
      // else the number) is the fallback, and falling back to the number is honest while showing nothing is
      // not.
      QString name;
      if (bankOwnsTheList) {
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

std::vector<int> InstrumentPanel::listedPrograms() const {
  std::vector<int> programs;
  if (bankCarriesNames()) {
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
    rebuildKeyMapTable();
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
  {
    std::string shown = instrument.name;
    if (bankCarriesNames()) {
      shown = displayedSampleName(bank_, bank_->articulationForProgram(instrument.program), shown);
    }
    name_->setText(QString::fromStdString(shown));
  }
  source_->setText(QString::fromStdString(instrument.source));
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
  // THE HIGHLIGHTED SAMPLE IS THE ONE THE INSTRUMENT USES (docs/19 item 4), so the sample list follows the
  // instrument rather than keeping whatever the previous instrument had selected.
  if (sampleView_ != nullptr) sampleView_->setSelectedSample(firstSample);
  // THE FF8/FF9 STANDARD FOLLOWS THE SELECTION, and this is the one place it is rebuilt from: the key map
  // is this instrument's own regions/records, and the destination table's column depends on its kind.
  // The rebuild happens now, after `loading_` is back false and the model is settled — never from inside a
  // cell's own edit, which would delete the QSpinBox that emitted it.
  rebuildKeyMapTable();
  rebuildDestTable();
  updateApplicationLine();
  updateSummary();
}

void InstrumentPanel::showResolvedSample(int sampleId) {
  // ONE PLACE where "the pane is now looking at this sample" happens, so the envelope, the waveform and the
  // keyboard's numbers can never disagree about which sound is on screen. The Win32 shell needed an explicit
  // note about this: the panel shows an INSTRUMENT while the sound belongs to a SAMPLE, and those are
  // different things by design.
  panelSample_ = sampleId;
  if (envelope_ != nullptr) {
    // The envelope comes from the BANK's articulation, not from the model's Sample: the eight ADSR bytes
    // are hardware, and the model deliberately carries documentation rather than hardware. A sample id
    // outside the bank has no envelope to show, and the pane says so rather than drawing a default.
    if (bank_ != nullptr && sampleId >= 0 && sampleId < static_cast<int>(bank_->articulationCount())) {
      envelope_->setArticulation(&bank_->articulations[static_cast<std::size_t>(sampleId)], sampleId);
    } else {
      envelope_->clear();
    }
  }
  if (sampleView_ != nullptr) {
    // The MODEL's half of the metadata under the waveform: the GM patch and bank, which are documentation
    // rather than hardware. The pane composes the hardware lines itself.
    const akseq::config::Sample* sample = model_.sampleById(sampleId);
    sampleView_->setMetadataExtra(
        sample == nullptr
            ? QString()
            : QStringLiteral("%1 %2   %3 %4")
                  .arg(QString::fromStdString(akseq::loc::tr("instrument.gmpatch")))
                  .arg(sample->generalMidiPatch < 0
                           ? QString::fromStdString(akseq::loc::tr("instrument.gm.unset"))
                           : QString::number(sample->generalMidiPatch))
                  .arg(QString::fromStdString(akseq::loc::tr("instrument.gmbank")))
                  .arg(sample->generalMidiBank));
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

void InstrumentPanel::commitFields() {
  if (loading_) return;

  const std::string newName = name_->text().toStdString();
  const std::string newSource = source_->text().toStdString();
  const int newPatch = gmPatch_->value();
  // 0 IS THE CONTROL'S "—" AND THE MODEL'S kDrumNoteAny, so it maps straight through; a melodic row
  // commits -1 instead, because it has no kit piece and "unassigned" is the honest value for one.
  const int newDrumNote = gmDrumNote_->value();

  bool changed = false;
  if (tab_ == 0) {
    // Indexed by ROW, not by program number. The list is built from `model_.instruments` in order and
    // `modelFromBank` creates a record for every program (0..127), so row == index; going through
    // `instrumentForProgram` would look up by program number and be a different thing that happens to
    // agree, which is the kind of coincidence that breaks the moment a program is missing.
    if (instrumentRow_ < 0 || instrumentRow_ >= static_cast<int>(model_.instruments.size())) return;
    auto& instrument = model_.instruments[static_cast<std::size_t>(instrumentRow_)];
    // THE TYPE SWITCH COMMITS THROUGH HERE TOO, so a click on it and an Enter in a text field cannot leave
    // the model and the widgets describing different states.
    const auto newKind = kindFromWidgets();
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
                        .arg(name_->text()));
      item->setToolTip(instrumentTip(instrument));
    }
    if (kindChanged) {
      rebuildKeyMapTable();
      rebuildDestTable();
      updateApplicationLine();
    }
  } else {
    // BY ID, not by row. The sample list lives in the sample view's left column now (docs/19 item 4), so
    // "the row you clicked" is no longer this panel's to read — and the old code passed a list ROW to
    // `sampleById`, which agreed with the id only while the two happened to be in the same order.
    auto* sample = model_.sampleById(currentSampleId_);
    if (sample == nullptr) return;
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
  if (envelope_ == nullptr) return QStringLiteral("(no envelope pane)");
  // The four original numbers say the curve is the REAL generator stepped sample by sample. The five added
  // ones are docs/19 item 2 read back off the laid-out widgets: the labels really are above their values, the
  // graph really is the small one, the space beside it really is kept, no box is drawn around a knob, and the
  // pane really is the FIRST thing in the stack (`stackY` in `summary()` is what turns this number and the
  // two below it into an order).
  return QStringLiteral(
             "points=%1 hasCurve=%2 attackLevel=%3 sustainLevel=%4"
             "  labelsAbove=%5/8 graph=%6x%7 openSpaceW=%8 knobCornersEmpty=%9/4 paneY=%10")
      .arg(envelope_->pointCount())
      .arg(envelope_->hasCurve() ? 1 : 0)
      .arg(envelope_->attackLevel())
      .arg(envelope_->sustainLevel())
      .arg(envelope_->labelsAboveCount())
      .arg(envelope_->graphWidth())
      .arg(envelope_->graphHeight())
      .arg(envelope_->openSpaceWidth())
      .arg(envelope_->knobCornersEmpty())
      .arg(envelope_->y());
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
             "  listRows=%9 listW=%10 listH=%11 waveW=%12 waveH=%13 selected=%14 paneY=%15%16")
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
               : QStringLiteral("  reason: %1").arg(sampleView_->emptyReason()));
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
             "  velocityTop=%22 velocityBottom=%23 monotone=%24 paneY=%25")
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
      .arg(keyboard_->y());
}

// =====================================================================================================
// THE FF8/FF9 INSTRUMENT STANDARD, part 1: the KEY MAP (docs/79 sections 79.2-79.4)
// =====================================================================================================

akseq::config::InstrumentKind InstrumentPanel::currentKind() const {
  if (instrumentRow_ >= 0 && instrumentRow_ < static_cast<int>(model_.instruments.size())) {
    return model_.instruments[static_cast<std::size_t>(instrumentRow_)].kind;
  }
  return akseq::config::InstrumentKind::Melodic;
}

void InstrumentPanel::applyMapHeaders(akseq::config::InstrumentKind kind) {
  if (mapTable_ == nullptr) return;
  static constexpr std::array<const char*, kMapColumnCount> kMelodicKeys = {
      "instrument.map.column.low",       "instrument.map.column.high",
      "instrument.map.column.sample",    "instrument.map.column.volume",
      "instrument.map.column.pan",       "instrument.map.column.reverb",
      "instrument.map.column.attack",    "instrument.map.column.sustainrate",
      "instrument.map.column.sustainmode", "instrument.map.column.release"};
  static constexpr std::array<const char*, kMapColumnCount> kDrumKeys = {
      "instrument.map.column.key",       "instrument.map.column.sample",
      "instrument.map.column.relunity",  "instrument.map.column.volume",
      "instrument.map.column.pan",       "instrument.map.column.reverb",
      "instrument.map.column.attack",    "instrument.map.column.sustainrate",
      "instrument.map.column.sustainmode", "instrument.map.column.release"};
  // THE FIELDS THE COLUMNS EDIT, in the same order as the headers. Two columns differ between the kinds
  // (a drum row has KEY and REL UNITY where a melodic row has LOW KEY and HIGH KEY); the other eight are
  // the same model fields in both tables.
  static constexpr std::array<MapField, kMapColumnCount> kMelodicFields = {
      MapField::LowKey,  MapField::HighKey,  MapField::Sample,     MapField::Volume,
      MapField::Pan,     MapField::Reverb,   MapField::Attack,     MapField::SustainRate,
      MapField::SustainMode, MapField::Release};
  static constexpr std::array<MapField, kMapColumnCount> kDrumFields = {
      MapField::Key,     MapField::Sample,   MapField::RelUnity,   MapField::Volume,
      MapField::Pan,     MapField::Reverb,   MapField::Attack,     MapField::SustainRate,
      MapField::SustainMode, MapField::Release};
  const bool drum = kind == akseq::config::InstrumentKind::Drum;
  mapFields_ = drum ? kDrumFields : kMelodicFields;
  QStringList headers;
  headers.reserve(kMapColumnCount);
  for (const char* key : (drum ? kDrumKeys : kMelodicKeys)) {
    headers << QString::fromStdString(akseq::loc::tr(key));
  }
  mapTable_->setHorizontalHeaderLabels(headers);
}

void InstrumentPanel::applyMapColumnWidths() {
  if (mapTable_ == nullptr) return;
  // EVERY COLUMN IS AT LEAST AS WIDE AS ITS CELL'S SPIN BOX, and at least as wide as its own header. The
  // view stretches each cell widget to its column, so the value is never squeezed into a fixed-width
  // widget, and a column made wider by its header does not leave the blank strip the old 60px widget left
  // sitting at its left edge. The 4px on top of the cell width is the view's own cell margin: a widget
  // whose minimum equals its column would otherwise be clamped against that margin. No column is
  // stretched — a stretched last section put its number at the far right of a wide empty cell (screenshot
  // 2026-10-18); the widths are uniform and the table leaves its leftover space outside the last column.
  const int cellWidth = mapCellMinimumWidth(mapTable_);
  QHeaderView* header = mapTable_->horizontalHeader();
  if (header == nullptr) return;
  for (int column = 0; column < mapTable_->columnCount(); ++column) {
    const int headerWidth = header->sectionSizeHint(column) + kMapHeaderPad;
    mapTable_->setColumnWidth(column, std::max(cellWidth + 4, headerWidth));
  }
}

void InstrumentPanel::updateMapButtons() {
  if (mapAdd_ == nullptr) return;
  // ADD is a model edit, so it needs an instrument to edit and a loaded song to belong to; REMOVE needs
  // a row. A disabled control is the honest state here: an ADD on an empty list would create nothing.
  const bool hasInstrument = loaded_ && tab_ == 0 && instrumentRow_ >= 0 &&
                             instrumentRow_ < static_cast<int>(model_.instruments.size());
  mapAdd_->setEnabled(hasInstrument);
  mapRemove_->setEnabled(mapTable_ != nullptr && mapTable_->rowCount() > 0);
}

void InstrumentPanel::rebuildKeyMapTable() {
  if (mapTable_ == nullptr) return;
  const akseq::config::InstrumentKind kind = currentKind();
  applyMapHeaders(kind);
  // THE COLUMNS ARE MEASURED HERE, after the headers changed with the kind (and with the language) and
  // before any cell is placed: their widths are the floor a cell's spin box needs, so the widget is never
  // narrower than the number it must show.
  applyMapColumnWidths();
  const int cellWidth = mapCellMinimumWidth(mapTable_);

  const akseq::config::Instrument* instrument = nullptr;
  if (instrumentRow_ >= 0 && instrumentRow_ < static_cast<int>(model_.instruments.size())) {
    instrument = &model_.instruments[static_cast<std::size_t>(instrumentRow_)];
  }
  const int sampleCount = static_cast<int>(model_.samples.size());
  const int rows = instrument == nullptr
                       ? 0
                       : kind == akseq::config::InstrumentKind::Drum
                             ? static_cast<int>(instrument->drumRecords.size())
                             : static_cast<int>(instrument->regions.size());

  mapLoading_ = true;
  // ZERO FIRST, THEN THE ROW COUNT: shrinking to zero is what DELETES the old cell widgets (and with them
  // their event filters and signal connections), so a rebuild cannot leak a QSpinBox bound to a stale row.
  mapTable_->setRowCount(0);
  mapTable_->setRowCount(rows);
  for (int row = 0; row < rows; ++row) {
    for (int column = 0; column < kMapColumnCount; ++column) {
      const MapField field = mapFields_[static_cast<std::size_t>(column)];
      // THE MODEL'S OWN VALUE FOR THIS CELL, read once before the widget exists; the spin box's range
      // clamps it and the model is never written while the table is being populated.
      int initial = 0;
      if (kind == akseq::config::InstrumentKind::Drum) {
        const akseq::config::InstrumentDrumRecord& record =
            instrument->drumRecords[static_cast<std::size_t>(row)];
        switch (field) {
          case MapField::Key: initial = record.key; break;
          case MapField::Sample: initial = record.sample; break;
          case MapField::RelUnity: initial = record.relUnityKey; break;
          case MapField::Volume: initial = record.volume; break;
          case MapField::Pan: initial = record.pan; break;
          case MapField::Reverb: initial = record.reverb; break;
          case MapField::Attack: initial = record.envelope.attack; break;
          case MapField::SustainRate: initial = record.envelope.sustainRate; break;
          case MapField::SustainMode: initial = record.envelope.sustainMode; break;
          case MapField::Release: initial = record.envelope.releaseRate; break;
          case MapField::LowKey:
          case MapField::HighKey:
            break;
        }
      } else {
        const akseq::config::InstrumentRegion& region =
            instrument->regions[static_cast<std::size_t>(row)];
        switch (field) {
          case MapField::LowKey: initial = region.lowKey; break;
          case MapField::HighKey: initial = region.highKey; break;
          case MapField::Sample: initial = region.sample; break;
          case MapField::Volume: initial = region.volume; break;
          case MapField::Pan: initial = region.pan; break;
          case MapField::Reverb: initial = region.reverb; break;
          case MapField::Attack: initial = region.envelope.attack; break;
          case MapField::SustainRate: initial = region.envelope.sustainRate; break;
          case MapField::SustainMode: initial = region.envelope.sustainMode; break;
          case MapField::Release: initial = region.envelope.releaseRate; break;
          case MapField::Key:
          case MapField::RelUnity:
            break;
        }
      }

      QSpinBox* spin = nullptr;
      if (field == MapField::SustainMode) {
        auto* mode = new SustainModeSpinBox(mapTable_);
        mode->setMode(initial);
        spin = mode;
      } else {
        auto* box = new QSpinBox(mapTable_);
        switch (field) {
          // KEYS: 0..127 for a region's range and for a kit record's index.
          case MapField::LowKey:
          case MapField::HighKey:
          case MapField::Key:
          case MapField::RelUnity:
            box->setRange(0, 127);
            break;
          // SAMPLE IDS: -1 is "unassigned" and is a real state, drawn as "—" rather than as sample 0.
          case MapField::Sample:
            box->setRange(-1, std::max(-1, sampleCount - 1));
            box->setSpecialValueText(QStringLiteral("—"));
            break;
          case MapField::Volume:
            box->setRange(0, 127);
            break;
          case MapField::Pan:
            box->setRange(-1, 127);
            box->setSpecialValueText(QStringLiteral("—"));
            break;
          case MapField::Reverb:
            box->setRange(-1, 1);
            box->setSpecialValueText(QStringLiteral("—"));
            break;
          // THE ENVELOPE FIELDS. Attack is 0..255 because bit 7 is the driver's exponential-attack flag
          // (docs/79 section 79.3); release is the driver's 5-bit rate.
          case MapField::Attack:
            box->setRange(0, 255);
            break;
          case MapField::SustainRate:
            box->setRange(0, 127);
            break;
          case MapField::Release:
            box->setRange(0, 31);
            break;
          case MapField::SustainMode:
            break;
        }
        box->setValue(clampTo(initial, box->minimum(), box->maximum()));
        spin = box;
      }
      // A CELL SPIN BOX THAT CAN ACTUALLY BE READ. The old fixed 60px was narrower than this pane's
      // generic QSpinBox padding plus the two sub-control buttons, so the value text collapsed to a sliver
      // and only the arrows showed. `mapSpin` narrows the padding (its rule is in setTheme), the width
      // comes from the font metrics, and the text is right-aligned because these are numbers. The width is
      // a MINIMUM, not a fixed width, so the view stretches the widget to fill its column and no blank
      // strip is left beside it.
      spin->setObjectName(QStringLiteral("mapSpin"));
      spin->setMinimumWidth(cellWidth);
      spin->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      // THE ROW IS SELECTED BY FOCUS, because the cell widget swallows the click that would have selected
      // it; `eventFilter` turns FocusIn into the row selection REMOVE ROW acts on.
      spin->installEventFilter(this);
      mapTable_->setCellWidget(row, column, spin);
      auto* item = new QTableWidgetItem();
      item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
      mapTable_->setItem(row, column, item);
      // THE EDIT WRITES THE MODEL, NOTHING ELSE. This handler must never rebuild the table: the QSpinBox
      // that emitted the signal is the table's own child, and a rebuild here would delete it mid-edit.
      connect(spin, &QSpinBox::valueChanged, this, [this, row, column, field, spin](int) {
        if (mapLoading_) return;
        const int value =
            field == MapField::SustainMode ? sustainModeFromIndex(spin->value()) : spin->value();
        onMapCellEdited(row, column, value);
      });
    }
  }

  // THE SECTION'S OWN WORDS, re-resolved here so `retranslate()` and a rebuild cannot disagree: every
  // string comes from the key it was built with, never from a second copy.
  keyMapHeading_->setText(QString::fromStdString(akseq::loc::tr("instrument.map.heading")));
  const bool drum = kind == akseq::config::InstrumentKind::Drum;
  keyMapKind_->setText(
      QString::fromStdString(akseq::loc::tr(drum ? "instrument.map.drums" : "instrument.map.regions")));
  mapAdd_->setText(
      QString::fromStdString(akseq::loc::tr(drum ? "instrument.map.add.kit" : "instrument.map.add")));
  mapAdd_->setToolTip(QString::fromStdString(
      akseq::loc::tr(drum ? "instrument.map.add.kit.tip" : "instrument.map.add.tip")));
  mapRemove_->setText(QString::fromStdString(akseq::loc::tr("instrument.map.remove")));
  mapRemove_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.map.remove.tip")));
  keyMapHint_->setText(QString::fromStdString(akseq::loc::tr(
      "instrument.map.hint.none", {{"add", mapAdd_->text().toStdString()}})));

  // NO MAP IS A REAL STATE, and the hint replaces the grid: the assigned samples cover the whole
  // keyboard, which is the FF4-FF7 shape the migration produces. The ADD button stays beside it.
  const bool hasMap = rows > 0;
  mapTable_->setVisible(hasMap);
  keyMapHint_->setVisible(!hasMap);
  if (hasMap) {
    // A TABLE THAT GROWS WITHOUT A CEILING WOULD PUSH THE SAMPLE VIEW OFF THE SCREEN: kMapVisibleRows rows
    // are shown at once and the table scrolls internally past that (the detail stack has its own scroll
    // area). THE SCROLL BAR IS PART OF THE HEIGHT: the old formula counted rows only, so when the ten
    // columns needed a horizontal scroll bar it took a row's worth of the viewport and the fifth row was
    // clipped — the "~4 rows" the screenshot showed.
    const int visibleRows = std::min(rows, kMapVisibleRows);
    mapTable_->setFixedHeight(kTableHeaderHeight + kTableRowHeight * visibleRows +
                              metrics::kScrollBarThickness + 10);
    mapSelectedRow_ = clampTo(mapSelectedRow_ < 0 ? 0 : mapSelectedRow_, 0, rows - 1);
    mapTable_->selectRow(mapSelectedRow_);
  } else {
    mapSelectedRow_ = -1;
  }
  mapLoading_ = false;
  updateMapButtons();
}

void InstrumentPanel::onMapCellEdited(int row, int column, int value) {
  if (mapLoading_ || !loaded_ || tab_ != 0) return;
  if (instrumentRow_ < 0 || instrumentRow_ >= static_cast<int>(model_.instruments.size())) return;
  if (column < 0 || column >= kMapColumnCount) return;
  auto& instrument = model_.instruments[static_cast<std::size_t>(instrumentRow_)];
  const MapField field = mapFields_[static_cast<std::size_t>(column)];
  const int lastSample = std::max(-1, static_cast<int>(model_.samples.size()) - 1);
  if (instrument.kind == akseq::config::InstrumentKind::Drum) {
    if (row < 0 || row >= static_cast<int>(instrument.drumRecords.size())) return;
    auto& record = instrument.drumRecords[static_cast<std::size_t>(row)];
    switch (field) {
      case MapField::Key: record.key = clampTo(value, 0, 127); break;
      case MapField::Sample: record.sample = clampTo(value, -1, lastSample); break;
      case MapField::RelUnity: record.relUnityKey = clampTo(value, 0, 127); break;
      case MapField::Volume: record.volume = clampTo(value, 0, 127); break;
      case MapField::Pan: record.pan = clampTo(value, -1, 127); break;
      case MapField::Reverb: record.reverb = clampTo(value, -1, 1); break;
      case MapField::Attack: record.envelope.attack = clampTo(value, 0, 255); break;
      case MapField::SustainRate: record.envelope.sustainRate = clampTo(value, 0, 127); break;
      case MapField::SustainMode: record.envelope.sustainMode = value; break;
      case MapField::Release: record.envelope.releaseRate = clampTo(value, 0, 31); break;
      case MapField::LowKey:
      case MapField::HighKey:
        break;
    }
  } else {
    if (row < 0 || row >= static_cast<int>(instrument.regions.size())) return;
    auto& region = instrument.regions[static_cast<std::size_t>(row)];
    switch (field) {
      case MapField::LowKey: region.lowKey = clampTo(value, 0, 127); break;
      case MapField::HighKey: region.highKey = clampTo(value, 0, 127); break;
      case MapField::Sample: region.sample = clampTo(value, -1, lastSample); break;
      case MapField::Volume: region.volume = clampTo(value, 0, 127); break;
      case MapField::Pan: region.pan = clampTo(value, -1, 127); break;
      case MapField::Reverb: region.reverb = clampTo(value, -1, 1); break;
      case MapField::Attack: region.envelope.attack = clampTo(value, 0, 255); break;
      case MapField::SustainRate: region.envelope.sustainRate = clampTo(value, 0, 127); break;
      case MapField::SustainMode: region.envelope.sustainMode = value; break;
      case MapField::Release: region.envelope.releaseRate = clampTo(value, 0, 31); break;
      case MapField::Key:
      case MapField::RelUnity:
        break;
    }
  }
  mapSelectedRow_ = row;
  // AN UNSAVED MODEL EDIT, the same class of change as a field commit, so it marks dirty and says so
  // through the status bar instead of replacing the widget (which would end the edit in progress).
  dirty_ = true;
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
  // A STRUCTURAL EDIT (the row count changed) is one of the two places a rebuild is correct — there is no
  // cell edit in flight here, only a button click.
  rebuildKeyMapTable();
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
  // The selection may now point past the end; `rebuildKeyMapTable` clamps it and highlights a surviving
  // row rather than leaving the table with nothing selected.
  rebuildKeyMapTable();
  updateSummary();
  emit statusMessage(QString::fromStdString(akseq::loc::tr("instrument.status.mapchanged")));
}

bool InstrumentPanel::eventFilter(QObject* watched, QEvent* event) {
  // THE ROW FOLLOWS THE CELL THE USER IS EDITING. QTableWidget's own selection never sees a click on a
  // cell widget, so without this REMOVE ROW would always act on whichever row happened to be selected
  // first. Mapping back through `cellWidget` keeps the widget the single source of truth for position.
  if (event != nullptr && event->type() == QEvent::FocusIn && mapTable_ != nullptr) {
    for (int row = 0; row < mapTable_->rowCount(); ++row) {
      for (int column = 0; column < mapTable_->columnCount(); ++column) {
        if (mapTable_->cellWidget(row, column) == watched) {
          mapSelectedRow_ = row;
          mapTable_->selectRow(row);
          return QWidget::eventFilter(watched, event);
        }
      }
    }
  }
  return QWidget::eventFilter(watched, event);
}

// =====================================================================================================
// THE FF8/FF9 INSTRUMENT STANDARD, part 2: the EFFECT DESTINATIONS
// =====================================================================================================

QString InstrumentPanel::targetDriverId() const {
  if (destTarget_ != nullptr) {
    const int index = destTarget_->currentIndex();
    if (index >= 0) return destTarget_->itemData(index).toString();
  }
  const std::string_view fallback = akseq::config::defaultDriver().id;
  return QString::fromUtf8(fallback.data(), static_cast<int>(fallback.size()));
}

const akseq::config::DriverInstrumentProfile& InstrumentPanel::targetProfile() const {
  const std::string id = targetDriverId().toStdString();
  if (const akseq::config::DriverInstrumentProfile* profile =
          akseq::config::instrumentProfileForDriver(id)) {
    return *profile;
  }
  // AN UNKNOWN ID FALLS BACK TO THE DEFAULT PROFILE rather than an empty one: `setOutputDriverId` selects
  // the default row in that case, so this branch is only reachable if the picker itself was rebuilt
  // without the registry.
  return akseq::config::defaultInstrumentProfile();
}

QString InstrumentPanel::applicationName() const {
  // THE THREE ANSWERS, in the order the shell's rule states them (Lead, 2026-10-18): every destination row
  // stored in instrument data -> "native"; otherwise a stream this build can write -> "importBake";
  // otherwise "noEncoder". One derivation for the sentence, the summary and the readback.
  const auto plan = akseq::config::planInstrumentEffects(targetProfile(), currentKind());
  bool allNative = true;
  for (const akseq::config::InstrumentEffectPlan& row : plan) {
    if (row.method.storage != akseq::config::EffectStorage::NativeInstrumentData &&
        row.method.storage != akseq::config::EffectStorage::SequenceInstrument) {
      allNative = false;
      break;
    }
  }
  if (allNative) return QStringLiteral("native");
  if (akseq::codec::akao::canBakeFor(targetProfile())) return QStringLiteral("importBake");
  return QStringLiteral("noEncoder");
}

QString InstrumentPanel::applicationSentence() const {
  const QString application = applicationName();
  if (application == QLatin1String("native")) {
    return QString::fromStdString(akseq::loc::tr("instrument.application.native"));
  }
  if (application == QLatin1String("importBake")) {
    return QString::fromStdString(akseq::loc::tr("instrument.application.importBake"));
  }
  // THE THIRD SENTENCE NAMES THE DRIVER, from the catalogue title the picker itself displays, so the
  // sentence and the combo row cannot call it two different things.
  std::string driverTitle = akseq::loc::tr("driver.unknown");
  if (const akseq::config::MusicSystemDriver* driver =
          akseq::config::driverById(targetDriverId().toStdString())) {
    driverTitle = akseq::loc::tr(driver->title);
  }
  return QString::fromStdString(
      akseq::loc::tr("instrument.application.noEncoder", {{"driver", driverTitle}}));
}

void InstrumentPanel::rebuildDestTable() {
  if (destTable_ == nullptr) return;
  destHeading_->setText(QString::fromStdString(akseq::loc::tr("instrument.dest.heading")));
  destDriverLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.dest.driver")));
  destTargetLabel_->setText(QString::fromStdString(akseq::loc::tr("instrument.dest.target")));
  destTable_->setHorizontalHeaderLabels(
      {QString::fromStdString(akseq::loc::tr("instrument.dest.column.effect")),
       QString::fromStdString(akseq::loc::tr("instrument.dest.column.storage")),
       QString::fromStdString(akseq::loc::tr("instrument.dest.column.carrier"))});

  const auto plan = akseq::config::planInstrumentEffects(targetProfile(), currentKind());
  destTable_->setRowCount(akseq::config::kInstrumentEffectCount);
  for (int i = 0; i < akseq::config::kInstrumentEffectCount; ++i) {
    const akseq::config::InstrumentEffectPlan& row = plan[static_cast<std::size_t>(i)];
    const akseq::config::EffectMethod& method = row.method;
    auto* effectItem = new QTableWidgetItem(
        QString::fromStdString(akseq::loc::tr(akseq::config::instrumentEffectNameKey(row.effect))));
    auto* storageItem = new QTableWidgetItem(
        QString::fromStdString(akseq::loc::tr(akseq::config::effectStorageNameKey(method.storage))));
    // THE CARRIER IS THE FORMAT'S OWN TEXT, wrapped in the storage word's sentence: the command/field
    // inside {command} is untranslated because it is a format fact, while "baked as"/"native:" is not.
    QString carrier;
    if (method.storage == akseq::config::EffectStorage::SequenceEvent) {
      carrier = QString::fromStdString(
          akseq::loc::tr("instrument.dest.bakedas", {{"command", std::string(method.carrier)}}));
    } else if (method.native()) {
      carrier = QString::fromStdString(
          akseq::loc::tr("instrument.dest.nativeas", {{"command", std::string(method.carrier)}}));
    }
    auto* carrierItem = new QTableWidgetItem(carrier);
    // WHEN THE FORMAT COULD STORE WHAT THIS BUILD BAKES (FF7's `0xEC` kit for a drum record's attenuation
    // and pan), the tooltip names that native home; the column itself keeps saying what will happen.
    if (!method.nativeCarrier.empty() && method.nativeStorage != method.storage) {
      carrierItem->setToolTip(QString::fromStdString(akseq::loc::tr(
          "instrument.dest.nativeas", {{"command", std::string(method.nativeCarrier)}})));
    }
    for (QTableWidgetItem* item : {effectItem, storageItem, carrierItem}) {
      item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    }
    destTable_->setItem(i, 0, effectItem);
    destTable_->setItem(i, 1, storageItem);
    destTable_->setItem(i, 2, carrierItem);
  }
}

void InstrumentPanel::updateApplicationLine() {
  if (destApplication_ == nullptr) return;
  destApplication_->setText(applicationSentence());
}

void InstrumentPanel::updateDriverLine() {
  if (destDriverValue_ == nullptr) return;
  // The RUNNING driver, re-resolved from its catalogue key: an F2 language switch must re-word this line
  // without the shell having to call setOutputDriverId again.
  destDriverValue_->setText(QString::fromStdString(
      runningDriverTitleKey_.empty() ? akseq::loc::tr("driver.unknown")
                                     : akseq::loc::tr(runningDriverTitleKey_)));
}

void InstrumentPanel::selectTargetDriver(const std::string& driverId) {
  if (destTarget_ == nullptr) return;
  for (int index = 0; index < destTarget_->count(); ++index) {
    if (destTarget_->itemData(index).toString().toStdString() == driverId) {
      if (destTarget_->currentIndex() != index) {
        // BLOCKED, because the caller (setOutputDriverId) rebuilds the table itself and a second rebuild
        // through the signal would double the work without changing the result.
        const QSignalBlocker blocker(destTarget_);
        destTarget_->setCurrentIndex(index);
      }
      return;
    }
  }
}

void InstrumentPanel::setOutputDriverId(const std::string& driverId) {
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(driverId);
  runningDriverTitleKey_ = driver != nullptr ? std::string(driver->title) : std::string();
  updateDriverLine();
  // AN UNKNOWN ID IS A REAL STATE (an old settings file naming a removed driver): the picker falls back to
  // the default profile rather than inventing a row for it, and the OUTPUT DRIVER line says so.
  selectTargetDriver(driver != nullptr ? driverId : std::string(akseq::config::defaultDriver().id));
  rebuildDestTable();
  updateApplicationLine();
  updateSummary();
}

// =====================================================================================================
// THE HEADLESS READBACK of the two sections
// =====================================================================================================

QString InstrumentPanel::instrumentMapSummary() const {
  const akseq::config::Instrument* instrument = nullptr;
  if (instrumentRow_ >= 0 && instrumentRow_ < static_cast<int>(model_.instruments.size())) {
    instrument = &model_.instruments[static_cast<std::size_t>(instrumentRow_)];
  }
  const akseq::config::InstrumentKind kind = currentKind();
  const QString mode = instrument == nullptr
                           ? QStringLiteral("none")
                           : kind == akseq::config::InstrumentKind::Drum ? QStringLiteral("drums")
                                                                        : QStringLiteral("regions");
  QString out = QStringLiteral("map kind=%1 row=%2 regions=%3 drums=%4\n")
                    .arg(mode)
                    .arg(instrumentRow_)
                    .arg(instrument == nullptr ? 0 : static_cast<int>(instrument->regions.size()))
                    .arg(instrument == nullptr ? 0 : static_cast<int>(instrument->drumRecords.size()));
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

  const auto plan = akseq::config::planInstrumentEffects(targetProfile(), kind);
  out += QStringLiteral("dest driver=\"%1\" rows=%2 application=%3\n")
             .arg(targetDriverId())
             .arg(akseq::config::kInstrumentEffectCount)
             .arg(applicationName());
  for (int i = 0; i < akseq::config::kInstrumentEffectCount; ++i) {
    const akseq::config::EffectMethod& method = plan[static_cast<std::size_t>(i)].method;
    out += QStringLiteral("  dest[%1] effect=%2 storage=%3 carrier=%4\n")
               .arg(i)
               .arg(QString::fromStdString(akseq::loc::tr(akseq::config::instrumentEffectNameKey(
                   static_cast<akseq::config::InstrumentEffect>(i)))))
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
  if (kindMelodic_ != nullptr) {
    kindMelodic_->setText(QString::fromStdString(akseq::loc::tr("instrument.kind.melodic")));
    kindMelodic_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.kind.set.melodic")));
  }
  if (kindDrum_ != nullptr) {
    kindDrum_->setText(QString::fromStdString(akseq::loc::tr("instrument.kind.drum")));
    kindDrum_->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.kind.set.drum")));
  }
  // THE FF8/FF9 STANDARD'S TWO SECTIONS. Their headings, sub-label, hint, button words, column headers,
  // effect names, storage words and the APPLICATION sentence all live in the catalogue, so the two tables
  // are REBUILT rather than re-worded — a rebuilt cell is the only way a storage word changes language.
  if (keyMapSection_ != nullptr) {
    rebuildKeyMapTable();
  }
  if (destSection_ != nullptr) {
    updateDriverLine();
    // The picker's rows carry catalogue KEYS in their order, so the titles are re-worded in place and the
    // selected id does not move. (The ids are item data, untouched by setItemText.)
    for (int i = 0; i < destTarget_->count() &&
                    i < static_cast<int>(akseq::config::drivers().size());
         ++i) {
      destTarget_->setItemText(
          i, QString::fromStdString(
                 akseq::loc::tr(akseq::config::drivers()[static_cast<std::size_t>(i)].title)));
    }
    rebuildDestTable();
    updateApplicationLine();
  }
  // The panes' own words, then this pane's heading through the one function that sets it.
  if (envelope_ != nullptr) envelope_->retranslate();
  if (sampleView_ != nullptr) sampleView_->retranslate();
  // The list rows carry names from the MODEL and the unit words in their tooltips, so they are rebuilt rather
  // than re-worded; the selection is re-shown by `rebuildList` itself.
  rebuildList();
  updateSummary();
}

void InstrumentPanel::updateSummary() {
  // THE COUNT COMES FROM THE SAME DERIVATION THE LIST IS BUILT FROM, so a heading cannot describe a list
  // other than the one on screen. It described 128 FF7 instruments above 22 FF4 rows for exactly one build.
  const int shown = tab_ == 0 ? static_cast<int>(listedPrograms().size())
                              : static_cast<int>(model_.samples.size());
  // The same two words `rebuildList` headed the list with, from the same two keys — the heading is
  // re-set here whenever a field commits, so it must not drift from the one the list was built with.
  heading_->setText(QStringLiteral("  %1 (%2)%3")
                        .arg(QString::fromStdString(akseq::loc::tr(
                            tab_ == 0 ? "app.tab.instruments" : "app.tab.samples")))
                        .arg(shown)
                        .arg(dirty_ ? QStringLiteral("  •") : QString()));
}

QString InstrumentPanel::summary() const {
  // THE LAYOUT, READ BACK. docs/19's five items are claims about arrangement and about absence, and neither
  // a compiler nor a screenshot answers them: this line carries the coordinates that do.
  //
  //   * item 1 — the Type switch is to the RIGHT of the fields (`typeX` > `fieldsX`), its label is the
  //     catalog's word ("TYPE"), and it has exactly two states;
  //   * items 2 and 3 — `stackY` gives the order of the three panes, which is the whole claim;
  //   * item 4 — the sample list is inside the sample view (`sampleListRows` > 0 at `sampleListW` wide) and
  //     the panel's own list column is HIDDEN on the Samples tab (`panelListShown=0`);
  //   * items 1 and 5 — the two removed sections are searched for in the widget tree by their own catalog
  //     headings and the count of labels carrying them is 0.
  const QWidget* details = envelope_ != nullptr ? envelope_->parentWidget() : nullptr;
  const int fieldY =
      (form_ != nullptr && details != nullptr) ? form_->mapTo(details, QPoint(0, 0)).y() : -1;
  const int envelopeY = envelope_ != nullptr ? envelope_->y() : -1;
  const int keyboardY = keyboard_ != nullptr ? keyboard_->y() : -1;
  const int sampleViewY = sampleView_ != nullptr ? sampleView_->y() : -1;
  // THE STACK ORDER, in one boolean: the sample view is FIRST (the user's later instruction), then the
  // envelope, then the keyboard. docs/19 item 2 wanted the envelope at the top and item 3 wanted the keyboard
  // above the sample view; the user has since asked for the sample view at the top, so that is what is
  // asserted — name what the pane IS, not what it was.
  const bool stackOrdered = sampleViewY >= 0 && sampleViewY < envelopeY && envelopeY < keyboardY;

  const int formX = form_ != nullptr ? form_->x() : -1;
  const int typeX = typeBlock_ != nullptr ? typeBlock_->x() : -1;
  const int switchStates =
      (kindMelodic_ != nullptr ? 1 : 0) + (kindDrum_ != nullptr ? 1 : 0);

  // The two headings whose sections were removed. Searched rather than asserted: a label that came back
  // would mean the section is still on screen somewhere in this pane.
  int assignedSections = 0;
  int detailSections = 0;
  const QString assignedHeading =
      QString::fromStdString(akseq::loc::tr("instrument.samples")).trimmed();
  const QString detailHeading = QString::fromStdString(akseq::loc::tr("pane.details")).trimmed();
  for (const QLabel* label : findChildren<QLabel*>()) {
    const QString text = label->text().trimmed();
    if (text == assignedHeading) {
      ++assignedSections;
    } else if (text == detailHeading) {
      ++detailSections;
    }
  }

  // HOW MANY GM PATCHES ARE ASSIGNED. The user's report was "Why are the GM values empty?" — and "empty" is a
  // count, not an adjective: -1 means unassigned, so this number is the one that says whether the file was read.
  int gmAssigned = 0;
  for (const auto& sample : model_.samples) {
    if (sample.generalMidiPatch >= 0) ++gmAssigned;
  }

  // THE FF8/FF9 STANDARD'S SECTIONS, READ BACK. These are APPENDED (the original fields keep their order and
  // their numbers, so a reader that parses the earlier ones is unaffected): the map's mode and row count, the
  // model's two map sizes, the selected target driver, the destination table's size and first storage word,
  // and the APPLICATION verdict the sentence below the table states.
  const akseq::config::Instrument* selectedInstrument = nullptr;
  if (instrumentRow_ >= 0 && instrumentRow_ < static_cast<int>(model_.instruments.size())) {
    selectedInstrument = &model_.instruments[static_cast<std::size_t>(instrumentRow_)];
  }
  const akseq::config::InstrumentKind mapKindEnum = currentKind();
  const QString mapKind =
      selectedInstrument == nullptr
          ? QStringLiteral("none")
          : mapKindEnum == akseq::config::InstrumentKind::Drum ? QStringLiteral("drums")
                                                               : QStringLiteral("regions");
  const int mapRows =
      selectedInstrument == nullptr
          ? 0
          : mapKindEnum == akseq::config::InstrumentKind::Drum
                ? static_cast<int>(selectedInstrument->drumRecords.size())
                : static_cast<int>(selectedInstrument->regions.size());
  const int regionCount =
      selectedInstrument == nullptr ? 0 : static_cast<int>(selectedInstrument->regions.size());
  const int drumCount =
      selectedInstrument == nullptr ? 0 : static_cast<int>(selectedInstrument->drumRecords.size());
  const QString destDriver = targetDriverId();
  const int targetDrivers = destTarget_ != nullptr ? destTarget_->count() : 0;
  const int destRows = destTable_ != nullptr ? destTable_->rowCount() : 0;
  const QString destFirstStorage =
      destRows > 0 && destTable_->item(0, 1) != nullptr ? destTable_->item(0, 1)->text() : QString();

  return QStringLiteral(
             "instruments=%1 samples=%2 tab=%3 dirty=%4"
             "  listColW=%5 panelListShown=%6"
             "  fieldsX=%7 typeX=%8 typeLabel=\"%9\" switchStates=%10 typeRightOfFields=%11"
             "  stackY: fields=%12 sampleView=%13 envelope=%14 keyboard=%15 order=%16"
             "  sampleListRows=%17 sampleListW=%18 sampleListH=%19 waveW=%20"
             "  gmAssigned=%21/%22 gmJson=%23"
             "  cornersEmpty: nameField=%24/4  removedSections: assignedSamples=%25 sampleDetails=%26"
             "  mapKind=%27 mapRows=%28 regionCount=%29 drumCount=%30"
             "  destDriver=\"%31\" targetDrivers=%32 destRows=%33 destFirstStorage=\"%34\" application=%35")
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
      .arg(fieldY)
      .arg(sampleViewY)
      .arg(envelopeY)
      .arg(keyboardY)
      .arg(stackOrdered ? QStringLiteral("PASS: sampleView<envelope<keyboard")
                        : QStringLiteral("FAIL: panes out of order"))
      .arg(sampleView_ != nullptr ? sampleView_->listCount() : 0)
      .arg(sampleView_ != nullptr ? sampleView_->listWidth() : 0)
      .arg(sampleView_ != nullptr ? sampleView_->listHeight() : 0)
      .arg(sampleView_ != nullptr ? sampleView_->waveWidth() : 0)
      .arg(gmAssigned)
      .arg(model_.samples.size())
      .arg(jsonStatus_.isEmpty() ? QStringLiteral("(not offered)") : jsonStatus_)
      .arg(cornerEmptyCount(name_))
      .arg(assignedSections)
      .arg(detailSections)
      .arg(mapKind)
      .arg(mapRows)
      .arg(regionCount)
      .arg(drumCount)
      .arg(destDriver)
      .arg(targetDrivers)
      .arg(destRows)
      .arg(destFirstStorage)
      .arg(applicationName());
}

}  // namespace akseq::ui
