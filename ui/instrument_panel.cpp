#include "instrument_panel.h"

#include "akseq/loc/loc.h"  // akseq::loc::tr — every user-visible word in this pane comes from the catalog

#include <QFormLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QScrollArea>
#include <QSpinBox>
#include <QToolButton>
#include <QPainter>
#include <QSet>
#include <QVBoxLayout>
#include <QtGlobal>

#include <algorithm>
#include <cstdio>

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

  // ---- 2. THE SAMPLE VIEW, AT THE TOP OF THE STACK. The user: "Sample View, please put the sample view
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

  // ---- 3. THE ENVELOPE, below the sample view.
  envelope_ = new EnvelopePane(theme_, details);
  detailColumn->addWidget(envelope_);

  // ---- 4. THE KEYBOARD, below the envelope.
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
                    "QToolButton { background: %8; color: %2; border: 1px solid %5; border-radius: 2px; padding: 5px 14px; font-weight: 600; font-size: " AKSEQ_QSS_PX_11 "; margin-right: 2px; }"
                    "QToolButton:hover { background: %6; color: %9; border-color: %7; }"
                    "QToolButton:checked { background: %7; color: %9; border: 1px solid %7; font-weight: bold; }")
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
  updateSummary();
}

void InstrumentPanel::setBank(const akseq::play::AkaoBank* bank,
                              const akseq::config::InstrumentNames& names) {
  bank_ = bank;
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
  rebuildList();
  // The Samples tab opens on a sample rather than on nothing, for the reason recorded in `setBank`: this
  // tab's list belongs to the sample view, so it has no `setCurrentRow(0)` of its own to run.
  if (tab_ == 1 && currentSampleId_ < 0 && !model_.samples.empty()) {
    showSample(model_.samples.front().id);
  }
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
    for (const int program : programs) {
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
      if (name.isEmpty()) {
        name = QString::fromStdString(model_.labelForProgram(program)).trimmed();
      }
      QString label = QStringLiteral("%1").arg(program, 3, 10, QLatin1Char('0'));
      if (!name.isEmpty() && name != QString::number(program)) {
        label += QStringLiteral("  %1").arg(name);
      }
      auto* item = new QListWidgetItem(label, list_);
      // Row == program in both shapes (`modelFromBank` records every program 0..127 in order, and the bank's
      // rows are program numbers themselves), so the tooltip's record is the same one `showInstrument` will
      // read when this row is selected.
      if (const akseq::config::Instrument* instrument = model_.instrumentForProgram(program)) {
        item->setToolTip(instrumentTip(*instrument));
      }
    }
  }

  loading_ = false;
  if (list_->count() > 0) list_->setCurrentRow(0);
  // THE LIST, PRINTED, for a headless check: the names in the widget are the thing the user is looking at,
  // and a screenshot alone cannot be grepped for "no FF7 name appears". Inert unless the variable is set.
  if (qEnvironmentVariableIsSet("AKSEQ_INSTRUMENT_LIST_DUMP")) {
    std::printf("instrument list: %d row(s), names from %s\n", list_->count(),
                bankCarriesNames() ? "the loaded bank" : "the FF7 catalogue");
    for (int i = 0; i < list_->count(); ++i) {
      std::printf("  [%2d] %s\n", i, list_->item(i)->text().toUtf8().constData());
    }
    std::fflush(stdout);
  }
  updateSummary();
}

bool InstrumentPanel::bankCarriesNames() const {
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
    instrument.name = newName;
    instrument.source = newSource;
    instrument.generalMidiPatch = newPatch;
    instrument.drumNote = drumNote;
    instrument.kind = newKind;

    // The list label and tooltip have to follow the edit, or the row would keep the old name while the field
    // shows the new one — the two would disagree and only one of them would be the model.
    if (auto* item = list_->item(instrumentRow_)) {
      item->setText(QStringLiteral("%1  %2")
                        .arg(instrumentRow_, 3, 10, QLatin1Char('0'))
                        .arg(name_->text()));
      item->setToolTip(instrumentTip(instrument));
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

  return QStringLiteral(
             "instruments=%1 samples=%2 tab=%3 dirty=%4"
             "  listColW=%5 panelListShown=%6"
             "  fieldsX=%7 typeX=%8 typeLabel=\"%9\" switchStates=%10 typeRightOfFields=%11"
             "  stackY: fields=%12 sampleView=%13 envelope=%14 keyboard=%15 order=%16"
             "  sampleListRows=%17 sampleListW=%18 sampleListH=%19 waveW=%20"
             "  gmAssigned=%21/%22 gmJson=%23"
             "  cornersEmpty: nameField=%24/4  removedSections: assignedSamples=%25 sampleDetails=%26")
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
      .arg(detailSections);
}

}  // namespace akseq::ui
