// Akao Sequencer — the MIDI import optimization modal (docs/153 §153.2/151.3).
//
// DESIGN NOTES THAT ARE NOT OBVIOUS FROM THE LAYOUT.
//   * The detection pane is the ANALYSIS's own deterministic lines, in file order. That is deliberate:
//     the user approves an import; the report they read before Import and the lines the converter emits
//     afterwards come from the same parse, so the two cannot disagree.
//   * "Recommended" and "Match current behaviour" are different starting points, not decoration. The
//     second is what the old importer did before this round (no markers, no driver-native effects), so a
//     user who wants yesterday's result can have it exactly.
//   * A control exists only for a policy the converter implements. Families whose converter has not
//     landed are still described in the detection pane; adding a control that changes nothing would be
//     the same silent half-feature this project keeps finding.

#include "midi_import_dialog.h"

#include "dialog_chrome.h"
#include "driver_picker.h"  // driverPickerLabel / outputWritersInCatalogueOrder: one label, one order
#include "io_dialogs.h"  // chooseSoundFontFile: the one .sf2 picker (the modal's Sound library row)

#include "akseq/config/driver.h"
#include "akseq/config/instrument_model.h"
#include "akseq/config/target_effects.h"
#include "akseq/driver/registry.h"
#include "akseq/loc/loc.h"
#include "akseq/sf2/sf2_import.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QShowEvent>
#include <QWindow>

#include <cstddef>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <vector>

namespace akseq::ui {
namespace {

[[nodiscard]] QString locText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

[[nodiscard]] QString locText(const char* key,
                              std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

[[nodiscard]] QString fromId(std::string_view id) {
  return QString::fromUtf8(id.data(), static_cast<int>(id.size()));
}

}  // namespace

MidiImportDialog::MidiImportDialog(const Theme& theme, akseq::midi::MidiAnalysis analysis,
                                   std::string targetDriverId, QString midiFilePath,
                                   akseq::config::InstrumentModel currentModel,
                                   const QString& currentCatalogueLabel, QWidget* parent)
    : QDialog(parent),
      theme_(theme),
      analysis_(std::move(analysis)),
      targetDriverId_(std::move(targetDriverId)),
      midiFilePath_(std::move(midiFilePath)),
      currentModel_(std::move(currentModel)),
      gmModel_(akseq::config::standardGeneralMidiModel()),
      currentCatalogueLabel_(currentCatalogueLabel) {
  // THE CATALOGUE IN FORCE STARTS AS THE CALLER'S, and `patchModel_` POINTS AT it rather than copying it:
  // `effectivePatchModel()` must hand the caller the exact model the analysis and the note were built
  // from, and the three library entries (caller's list / SoundFont / GM numbering) simply re-point it.
  patchModel_ = &currentModel_;
  setWindowTitle(locText("midiimport.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(760);
  setStyleSheet(theme_.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(10);

  // ---- header --------------------------------------------------------------------------------
  auto* headerRow = new QHBoxLayout();
  headerRow->setContentsMargins(0, 0, 0, 0);
  auto* title = new QLabel(locText("midiimport.title"), this);
  title->setObjectName(QStringLiteral("dialogHeaderTitle"));
  headerRow->addWidget(title);
  headerRow->addStretch(1);
  headerRow->addWidget(makeModalCloseButton(this));
  column->addLayout(headerRow);

  // WHAT THIS MODAL IS, in one muted sentence under the title — the same placement as the other modals'
  // descriptions (Export's note, Preferences' hints). The user's 2026-11-04 order was "modernize it and
  // bring it up to design standards similar to what the other modals are using", and this modal's old
  // shape differed from them in exactly three ways: no description, no framed cards, and a ragged
  // left-aligned label column. All three are answered here.
  auto* desc = new QLabel(locText("midiimport.desc"), this);
  desc->setWordWrap(true);
  desc->setObjectName(QStringLiteral("openCardDesc"));
  column->addWidget(desc);

  // A BOLD IN-CARD SECTION HEADING, the same treatment as PreferencesDialog's "Status" heading
  // (help_dialogs.cpp sectionLabel — a plain label with a bold font, because the theme styles bold
  // section text through the font, not through an object name).
  const auto sectionHeader = [this](const QString& text) {
    auto* label = new QLabel(text, this);
    QFont font = label->font();
    font.setBold(true);
    label->setFont(font);
    return label;
  };

  // THE TWO LAYOUT HELPERS. `makeCard` is the export modal's `dialogCard` frame; `makeForm` is the
  // Preferences pages' right-aligned form. Five option cards and one status strip are built from
  // them, so the sections cannot drift apart in spacing or alignment.
  const auto makeCard = [this](QVBoxLayout*& layout) {
    auto* card = new QFrame(this);
    card->setObjectName(QStringLiteral("dialogCard"));
    layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(8);
    return card;
  };
  const auto makeForm = []() {
    auto* f = new QFormLayout();
    f->setContentsMargins(0, 0, 0, 0);
    f->setHorizontalSpacing(16);
    f->setVerticalSpacing(9);
    f->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    f->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    return f;
  };

  // ---- THE OPTIONS: TWO COLUMNS OF SECTIONED CARDS (the user, 2026-11-04: "prioritize making the
  // layout a 2 column layout and section off the options into their own areas"). The left column
  // carries the machine and the patch catalogue it resolves through; the right carries the performance
  // gestures and the structure. PEDALS AND TOUCH sits in the RIGHT column with the other performance
  // gestures (it is the same family: sustain, aftertouch, legato, inferred slurs), which is what keeps
  // the two columns balanced now that the Sound library is a fourth card — a dialog taller than the
  // screen cannot be read at all, and the gate measures that height against the screen (2026-11-07:
  // 1053 px against a 1032 px work area with the touch card on the left; see gate_midi_import [D]).
  auto* twoColumns = new QHBoxLayout();
  twoColumns->setSpacing(10);
  auto* leftColumn = new QVBoxLayout();
  leftColumn->setSpacing(10);
  auto* rightColumn = new QVBoxLayout();
  rightColumn->setSpacing(10);
  twoColumns->addLayout(leftColumn, 1);
  twoColumns->addLayout(rightColumn, 1);

  // NOTE PLACEMENT: a section's helper text is a FULL-WIDTH note under its form, never a field row
  // inside it. A word-wrapped QLabel placed in a QFormLayout field column gets its row height
  // measured for one line and the next row paints over the rest — the first restyle pass shipped
  // exactly that clip under the Output driver row. A QVBoxLayout measures a wrapping label
  // correctly, which is why the Preferences pages keep their notes outside the form too.

  // ---- LEFT 1: THE OUTPUT DRIVER (the picker from 2026-11-04 — see its own comment below) ----
  QVBoxLayout* targetLayout = nullptr;
  auto* targetCard = makeCard(targetLayout);
  targetLayout->addWidget(sectionHeader(locText("midiimport.target")));
  auto* targetForm = makeForm();
  // THE TARGET IS A PICKER (the user, 2026-11-04: "just add to the midi import modal the driver that the
  // user will want to use"). The card's MIDI route can run on a bare launch where no session has ever
  // named a target, and a user importing into an existing session may still want a different machine —
  // so every registered output writer is offered, the id the constructor received is only the INITIAL
  // selection, and the conversion runs for whatever the user settles on. The names are the catalogue's
  // own titles, so the picker cannot drift from what the Song tab calls the same driver.
  targetDriver_ = new QComboBox(targetCard);
  targetDriver_->setObjectName(QStringLiteral("midiImportTargetDriver"));
  // THE ORDER IS THE CATALOGUE'S RELEASE ORDER, WITH THE SYSTEM BEFORE THE GAME (the user, 2026-11-08):
  // `outputWritersInCatalogueOrder` asks the registry WHICH ids have a writer and the catalogue for the
  // order, so this picker reads "SFC/SNES - FINAL FANTASY IV ... PSX - FINAL FANTASY VII" like the other
  // four. Registration order is the ff7 fallback rule, not a UI order.
  for (const akseq::driver::OutputDriver* writer : outputWritersInCatalogueOrder()) {
    const std::string id(writer->id());
    const akseq::config::MusicSystemDriver* row = akseq::config::driverById(id);
    if (row == nullptr) continue;
    targetDriver_->addItem(driverPickerLabel(*row), QVariant(QString::fromStdString(id)));
  }
  // THE SELECTION IS BY ID, never by position: the incoming id is the session's target and the list's
  // order is release order. An id with no row falls back to the build's default driver (ff7), the same
  // fact `selectedOutputDriverId`/`kDefaultDriverId` answer on the other pickers.
  int initialTarget = targetDriver_->findData(QVariant(QString::fromStdString(targetDriverId_)));
  if (initialTarget < 0) {
    initialTarget = targetDriver_->findData(
        QVariant(QString::fromStdString(std::string(akseq::config::kDefaultDriverId))));
  }
  targetDriver_->setCurrentIndex(initialTarget >= 0 ? initialTarget : 0);
  targetForm->addRow(QString(), targetDriver_);
  targetLayout->addLayout(targetForm);
  // The budget and the capability note travel UNDER the form, full width — see NOTE PLACEMENT above.
  budget_ = new QLabel(targetCard);
  budget_->setWordWrap(true);
  budget_->setObjectName(QStringLiteral("dialogNote"));
  buildTargetLine();
  targetLayout->addWidget(budget_);
  leftColumn->addWidget(targetCard);

  // ---- LEFT 2: THE SOUND LIBRARY (the user's 2026-11-07 request: "the import soundfont library
  // option should be in the MIDI open modal shouldn't it?"). WHICH CATALOGUE PATCH MATCHING RESOLVES
  // THROUGH is a property of the import, not of the session, so it belongs beside the output driver:
  // the file's GM numbers are translated into a driver's program numbers through this table (docs/160
  // §160.2). Entry 0 is the catalogue the caller already resolved (the output driver's own instrument
  // list, in the normal case); entry 1 asks for an `.sf2` HERE, without leaving the modal; entry 2
  // writes the file's GM numbers unchanged.
  QVBoxLayout* libraryLayout = nullptr;
  auto* libraryCard = makeCard(libraryLayout);
  libraryLayout->addWidget(sectionHeader(locText("midiimport.section.library")));
  auto* libraryForm = makeForm();
  librarySource_ = new QComboBox(libraryCard);
  librarySource_->setObjectName(QStringLiteral("midiImportLibrary"));
  librarySource_->addItem(locText("midiimport.library.current"));
  librarySource_->addItem(locText("midiimport.library.soundfont"));
  librarySource_->addItem(locText("midiimport.library.gm"));
  libraryForm->addRow(locText("midiimport.library.source"), librarySource_);
  libraryLayout->addLayout(libraryForm);
  // THE NOTE IS A FULL-WIDTH LABEL UNDER THE FORM, never a field row: the same NOTE PLACEMENT rule the
  // Output driver's budget/note line follows above. It says which catalogue is in force and how much of
  // it declares a GM patch, so "resolved" cannot be read as "matched" without the counts beside it.
  libraryNote_ = new QLabel(libraryCard);
  libraryNote_->setWordWrap(true);
  libraryNote_->setObjectName(QStringLiteral("dialogNote"));
  libraryLayout->addWidget(libraryNote_);
  leftColumn->addWidget(libraryCard);

  // ---- LEFT 3: PRESET AND THE MIX --------------------------------------------------------------
  QVBoxLayout* presetsLayout = nullptr;
  auto* presetsCard = makeCard(presetsLayout);
  presetsLayout->addWidget(sectionHeader(locText("midiimport.section.presets")));
  auto* presetsForm = makeForm();
  preset_ = new QComboBox(presetsCard);
  preset_->setObjectName(QStringLiteral("midiImportPreset"));
  preset_->addItem(locText("midiimport.preset.recommended"));
  preset_->addItem(locText("midiimport.preset.current"));
  presetsForm->addRow(locText("midiimport.preset"), preset_);
  levels_ = new QComboBox(presetsCard);
  levels_->setObjectName(QStringLiteral("midiImportLevels"));
  levels_->addItem(locText("midiimport.levels.ramp"));
  levels_->addItem(locText("midiimport.levels.oneToOne"));
  presetsForm->addRow(locText("midiimport.levels"), levels_);
  reverb_ = new QComboBox(presetsCard);
  reverb_->setObjectName(QStringLiteral("midiImportReverb"));
  reverb_->addItem(locText("midiimport.reverb.file"));
  reverb_->addItem(locText("midiimport.reverb.off"));
  presetsForm->addRow(locText("midiimport.reverb"), reverb_);
  markers_ = new QCheckBox(locText("midiimport.markers"), presetsCard);
  markers_->setObjectName(QStringLiteral("midiImportMarkers"));
  presetsForm->addRow(QString(), markers_);
  presetsLayout->addLayout(presetsForm);

  // ---- LEFT 4: PEDALS AND TOUCH (docs/153 §153.3) ----------------------------------------------
  QVBoxLayout* touchLayout = nullptr;
  auto* touchCard = makeCard(touchLayout);
  touchLayout->addWidget(sectionHeader(locText("midiimport.section.touch")));
  auto* touchForm = makeForm();
  sustain_ = new QComboBox(touchCard);
  sustain_->setObjectName(QStringLiteral("midiImportSustain"));
  sustain_->addItem(locText("midiimport.sustain.baked"));
  sustain_->addItem(locText("midiimport.sustain.events"));
  touchForm->addRow(locText("midiimport.sustain"), sustain_);
  aftertouch_ = new QComboBox(touchCard);
  aftertouch_->setObjectName(QStringLiteral("midiImportAftertouch"));
  aftertouch_->addItem(locText("midiimport.aftertouch.off"));
  aftertouch_->addItem(locText("midiimport.aftertouch.expression"));
  touchForm->addRow(locText("midiimport.aftertouch"), aftertouch_);
  legato_ = new QComboBox(touchCard);
  legato_->setObjectName(QStringLiteral("midiImportLegato"));
  legato_->addItem(locText("midiimport.legato.baked"));
  legato_->addItem(locText("midiimport.legato.slur"));
  touchForm->addRow(locText("midiimport.legato"), legato_);
  // THE SLUR INFERENCE ROW (docs/153 §153.11k). It is not the CC 68 row above: this file (and most MIDI
  // files) carry no legato state at all, so the converter infers slur runs from the part's own notes -
  // one sounding voice per part; chords and overlapping parts are refused and named in the report.
  autoSlur_ = new QComboBox(touchCard);
  autoSlur_->setObjectName(QStringLiteral("midiImportAutoSlur"));
  autoSlur_->addItem(locText("midiimport.autoslur.auto"));
  autoSlur_->addItem(locText("midiimport.autoslur.off"));
  autoSlur_->setToolTip(locText("midiimport.autoslur.desc"));
  touchForm->addRow(locText("midiimport.autoslur"), autoSlur_);
  touchLayout->addLayout(touchForm);
  leftColumn->addWidget(presetsCard);
  leftColumn->addStretch(1);

  // WHAT THE FILE HAS, per family. The offer exists only when the file HAS the gesture and the target
  // HAS a command for it; anything else would be a control that either does nothing or writes an event
  // the target drops. The flags feed `refreshForTarget()` below.
  for (const akseq::midi::MidiChannelAnalysis& channel : analysis_.channels) {
    if (!channel.vibratoDetected) continue;
    vibratoDetected_ = true;
    if (channel.vibratoDelayTicks > detectedVibratoDelay_) {
      detectedVibratoDelay_ = channel.vibratoDelayTicks;
    }
  }
  for (const akseq::midi::MidiChannelAnalysis& channel : analysis_.channels) {
    if (channel.pitchSlideCount > 0) pitchSlideDetected_ = true;
    if (channel.sustainEvents > 0) sustainDetected_ = true;
    if (channel.channelPressureEvents > 0) aftertouchDetected_ = true;
    if (channel.legatoEvents > 0) legatoDetected_ = true;
  }
  loopDetected_ = !analysis_.loopPoints.empty();

  // ---- RIGHT 1: ARTICULATION GESTURES (docs/153 §153.3) ----------------------------------------
  QVBoxLayout* gesturesLayout = nullptr;
  auto* gesturesCard = makeCard(gesturesLayout);
  gesturesLayout->addWidget(sectionHeader(locText("midiimport.section.gestures")));
  auto* gesturesForm = makeForm();
  vibrato_ = new QComboBox(gesturesCard);
  vibrato_->setObjectName(QStringLiteral("midiImportVibrato"));
  vibrato_->addItem(locText("midiimport.vibrato.off"));
  vibrato_->addItem(locText("midiimport.vibrato.native"));
  gesturesForm->addRow(locText("midiimport.vibrato"), vibrato_);

  // The delay is the vibrato row's own second line: the combo and the custom spin live in one field
  // pair, indented to the field column under the combo they refine.
  auto* delayField = new QWidget(gesturesCard);
  auto* delayLayout = new QHBoxLayout(delayField);
  delayLayout->setContentsMargins(0, 0, 0, 0);
  delayLayout->setSpacing(metrics::kPadSmall);
  vibratoDelay_ = new QComboBox(delayField);
  vibratoDelay_->setObjectName(QStringLiteral("midiImportVibratoDelay"));
  vibratoDelay_->addItem(locText("midiimport.vibrato.delay.detected",
                                 {{"ticks", std::to_string(detectedVibratoDelay_)}}));
  vibratoDelay_->addItem(locText("midiimport.vibrato.delay.zero"));
  vibratoDelay_->addItem(locText("midiimport.vibrato.delay.custom"));
  vibratoCustomDelay_ = new QSpinBox(delayField);
  vibratoCustomDelay_->setObjectName(QStringLiteral("midiImportVibratoDelayValue"));
  vibratoCustomDelay_->setRange(0, 255);
  vibratoCustomDelay_->setValue(detectedVibratoDelay_);
  vibratoCustomDelay_->setEnabled(false);
  delayLayout->addWidget(vibratoDelay_);
  delayLayout->addWidget(vibratoCustomDelay_);
  delayLayout->addStretch(1);
  gesturesForm->addRow(locText("midiimport.vibrato.delay"), delayField);

  vibratoDepthFollows_ = new QCheckBox(locText("midiimport.vibrato.depthFollows"), gesturesCard);
  vibratoDepthFollows_->setObjectName(QStringLiteral("midiImportVibratoDepthFollows"));
  vibratoDepthFollows_->setChecked(true);
  gesturesForm->addRow(QString(), vibratoDepthFollows_);

  pitch_ = new QComboBox(gesturesCard);
  pitch_->setObjectName(QStringLiteral("midiImportPitch"));
  pitch_->addItem(locText("midiimport.pitch.instant"));
  pitch_->addItem(locText("midiimport.pitch.slide"));
  gesturesForm->addRow(locText("midiimport.pitch"), pitch_);
  gesturesLayout->addLayout(gesturesForm);
  rightColumn->addWidget(gesturesCard);
  // THE PEDALS-AND-TOUCH CARD BUILT ABOVE JOINS THE GESTURES COLUMN: it is the same kind of option
  // (sustain pedal, aftertouch, CC 68 legato, inferred slurs), and it is what balances the two columns
  // now that the Sound library card sits on the left under the output driver.
  rightColumn->addWidget(touchCard);

  // ---- RIGHT 2: REPEATED BARS AND THE FILE'S SONG LOOP (docs/153 §153.6) ----------------------
  QVBoxLayout* repeatsLayout = nullptr;
  auto* repeatsCard = makeCard(repeatsLayout);
  repeatsLayout->addWidget(sectionHeader(locText("midiimport.repeats")));
  auto* repeatsForm = makeForm();
  repeats_ = new QComboBox(repeatsCard);
  repeats_->setObjectName(QStringLiteral("midiImportRepeats"));
  repeats_->addItem(locText("midiimport.repeats.baked"));
  repeats_->addItem(locText("midiimport.repeats.fold"));
  repeatsForm->addRow(QString(), repeats_);
  minPasses_ = new QSpinBox(repeatsCard);
  minPasses_->setObjectName(QStringLiteral("midiImportRepeatsPasses"));
  minPasses_->setRange(2, 8);
  minPasses_->setValue(2);
  repeatsForm->addRow(locText("midiimport.repeats.passes"), minPasses_);
  loopMarkers_ = new QCheckBox(locText("midiimport.repeats.markers"), repeatsCard);
  loopMarkers_->setObjectName(QStringLiteral("midiImportRepeatsMarkers"));
  repeatsForm->addRow(QString(), loopMarkers_);
  repeatsLayout->addLayout(repeatsForm);
  rightColumn->addWidget(repeatsCard);
  rightColumn->addStretch(1);
  column->addLayout(twoColumns);

  // ---- THE STATUS STRIP, FULL WIDTH AT THE BOTTOM (the user, 2026-11-04: "put the status text on
  // the bottom"). What the file was found to contain — the analysis the conversion will run from —
  // reads as a readout under the choices, the same place the Preferences pages put their status.
  QVBoxLayout* statusLayout = nullptr;
  auto* statusCard = makeCard(statusLayout);
  statusLayout->addWidget(sectionHeader(locText("midiimport.detected")));
  // NO SUMMARY LINE BESIDE THE HEADER. The pane's own first line IS that sentence ("format 1, 960
  // ticks per quarter, ..."), and the round that printed both shipped a taller dialog whose layout
  // then compressed the option cards above it — the presets card's rows overlapped at the dialog's
  // own minimum size. The pane is the readout; one copy of the facts keeps the page short enough to
  // lay out without squeezing anything.
  detected_ = new QPlainTextEdit(statusCard);
  detected_->setReadOnly(true);
  detected_->setObjectName(QStringLiteral("midiImportDetected"));
  detected_->setMinimumHeight(100);
  detected_->setMaximumHeight(150);
  rebuildDetectedPane();
  statusLayout->addWidget(detected_);
  // THE GM DEFAULTS FOOTNOTE closes the readout: it is a fact about what the conversion falls back
  // to, which is status text like the pane above it.
  auto* calibrationNote = new QLabel(locText("midiimport.calibration.defaults"), statusCard);
  calibrationNote->setWordWrap(true);
  calibrationNote->setObjectName(QStringLiteral("dialogNote"));
  statusLayout->addWidget(calibrationNote);
  column->addWidget(statusCard);

  auto enableVibratoDetails = [this]() {
    const bool native = vibrato_ != nullptr && vibrato_->isEnabled() &&
                        vibrato_->currentIndex() == 1;
    if (vibratoDelay_ != nullptr) vibratoDelay_->setEnabled(native);
    if (vibratoDepthFollows_ != nullptr) vibratoDepthFollows_->setEnabled(native);
    if (vibratoCustomDelay_ != nullptr) {
      vibratoCustomDelay_->setEnabled(native && vibratoDelay_ != nullptr &&
                                      vibratoDelay_->currentIndex() == 2);
    }
  };
  connect(vibrato_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [enableVibratoDetails](int) { enableVibratoDetails(); });
  connect(vibratoDelay_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [enableVibratoDetails](int) { enableVibratoDetails(); });

  // ---- footer --------------------------------------------------------------------------------
  auto* buttons = new QDialogButtonBox(this);
  buttons->addButton(locText("dialog.cancel"), QDialogButtonBox::RejectRole);
  auto* importButton = buttons->addButton(locText("midiimport.import"),
                                          QDialogButtonBox::AcceptRole);
  importButton->setObjectName(QStringLiteral("primaryButton"));
  importButton->setDefault(true);
  connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
    readControlsIntoChoices();
    accept();
  });
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);

  // The preset is applied last so it can set every control it owns; a user edit after this point is not
  // re-interpreted as a preset change (the preset combo simply keeps showing what was last selected).
  connect(preset_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [this](int index) { applyPreset(index); });
  // THE TARGET-DEPENDENT STATE IS APPLIED IN ONE PLACE (`refreshForTarget`), so the initial build and a
  // picker change cannot drift: the availability flags, the rows' enable/tooltip state and the budget
  // line all follow the selection, then the preset re-applies on top of it.
  refreshForTarget();
  // CHANGING THE TARGET RE-DECIDES WHAT THE MACHINE CAN OFFER. A choice made for the previous target
  // (native vibrato, say) may not exist on the new one, so the preset resets to Recommended for it:
  // re-applying preset 0 is the honest default, and the rows the new target CAN offer re-light per the
  // file's own detections. setCurrentIndex(0) fires the preset signal itself when the index moves; when
  // Recommended is already shown, applyPreset(0) runs directly instead.
  connect(targetDriver_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
    const QVariant id = targetDriver_->currentData();
    if (id.isValid()) targetDriverId_ = id.toString().toStdString();
    refreshForTarget();
    if (preset_ != nullptr) {
      if (preset_->currentIndex() == 0) {
        applyPreset(0);
      } else {
        preset_->setCurrentIndex(0);
      }
    }
  });
  // THE SOUND LIBRARY ROW RE-RUNS THE ANALYSIS, ALWAYS FOR THE SAME FILE AND TARGET, with the catalogue
  // the new entry selects (docs/160 §160.3). That is what keeps the detected pane and the conversion
  // agreeing about the program a channel resolves to: the pane is rebuilt from a fresh parse, not edited.
  connect(librarySource_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [this](int index) { onLibrarySourceChanged(index); });
  applyPreset(0);
  // AFTER the preset has read every control, so the note describes the catalogue actually in force for
  // the choices the dialog opens with.
  rebuildLibraryNote();
}

// THE DETECTED PANE'S ONE BUILDER. The constructor writes it from the analysis it was handed; a Sound
// library change writes it from the analysis that choice produced. One body, so the two cannot render the
// same analysis differently.
void MidiImportDialog::rebuildDetectedPane() {
  if (detected_ == nullptr) return;
  std::ostringstream pane;
  // THE ANALYSIS'S TRAILING TARGET LINE IS SKIPPED, not duplicated: it names the target the analysis
  // was run with, and the picker above now lets the user change that before Import — a stale "target
  // ff7" line under a picker showing FF9 would be the pane contradicting the control beside it. Every
  // other target fact (budget, capability note) is rebuilt live by `buildTargetLine()`; the pane keeps
  // the file's own facts, which do not depend on the target.
  bool written = false;
  for (std::size_t i = 0; i < analysis_.lines.size(); ++i) {
    if (analysis_.lines[i].rfind("target ", 0) == 0) continue;
    if (written) pane << '\n';
    pane << analysis_.lines[i];
    written = true;
  }
  // The pane already carries the analysis's own per-channel RPN 0/5, tuning and GM2 NRPN lines; appending
  // calibrationSummary() again duplicated them (audit finding). The summary stays available for callers
  // that want only the non-default channels, but the pane no longer prints it twice.
  detected_->setPlainText(QString::fromStdString(pane.str()));
}

void MidiImportDialog::refreshForTarget() {
  // THE FLAGS FIRST: every row below reads them, and `applyPreset` reads them after this returns. The
  // same table lookup the constructor used to inline — a target has its capabilities or it has not.
  const akseq::config::TargetEffectCapabilities* capabilities =
      akseq::config::targetEffectCapabilities(targetDriverId_);
  vibratoNativeAvailable_ =
      capabilities != nullptr &&
      akseq::config::supportsNative(*capabilities, akseq::config::MidiEffectFamily::Vibrato);
  pitchSlideAvailable_ =
      capabilities != nullptr &&
      akseq::config::supportsNative(*capabilities, akseq::config::MidiEffectFamily::PitchSlide);
  sustainNativeAvailable_ =
      capabilities != nullptr &&
      akseq::config::supportsNative(*capabilities, akseq::config::MidiEffectFamily::SustainPedal);
  aftertouchAvailable_ =
      capabilities != nullptr &&
      akseq::config::supportsNative(*capabilities, akseq::config::MidiEffectFamily::Expression);
  legatoAvailable_ =
      capabilities != nullptr &&
      akseq::config::supportsNative(*capabilities, akseq::config::MidiEffectFamily::Legato);
  repeatsAvailable_ = capabilities != nullptr &&
                      (akseq::config::supportsNative(*capabilities,
                                                     akseq::config::MidiEffectFamily::SongLoop) ||
                       akseq::config::supportsNative(*capabilities,
                                                     akseq::config::MidiEffectFamily::CountedLoop));

  // EACH ROW'S OFFER IS "the file has it AND the target can carry it". Both halves are said out loud in
  // the tooltip, and a row the target just gained is re-enabled — the picker can move in either
  // direction, unlike the constructor, whose widgets always started fresh.
  const auto offer = [this](QComboBox* row, bool detected, bool available, const char* noneKey,
                            const char* unavailableKey) {
    if (row == nullptr) return;
    if (!detected) {
      row->setEnabled(false);
      row->setToolTip(locText(noneKey));
    } else if (!available) {
      row->setEnabled(false);
      row->setToolTip(locText(unavailableKey));
    } else {
      row->setEnabled(true);
      row->setToolTip(QString());
    }
  };
  offer(vibrato_, vibratoDetected_, vibratoNativeAvailable_, "midiimport.vibrato.none",
        "midiimport.vibrato.unavailable");
  offer(pitch_, pitchSlideDetected_, pitchSlideAvailable_, "midiimport.pitch.none",
        "midiimport.pitch.unavailable");
  offer(sustain_, sustainDetected_, sustainNativeAvailable_, "midiimport.sustain.none",
        "midiimport.sustain.unavailable");
  offer(aftertouch_, aftertouchDetected_, aftertouchAvailable_, "midiimport.aftertouch.none",
        "midiimport.aftertouch.unavailable");
  offer(legato_, legatoDetected_, legatoAvailable_, "midiimport.legato.none",
        "midiimport.legato.unavailable");
  // The slur inference is available whenever the TARGET has a slur command; it does not need the file to
  // carry a CC 68 switch (the inference is exactly the case where the file carries none).
  if (autoSlur_ != nullptr) {
    autoSlur_->setEnabled(legatoAvailable_);
    autoSlur_->setToolTip(legatoAvailable_ ? locText("midiimport.autoslur.desc")
                                           : locText("midiimport.autoslur.unavailable"));
  }
  // Repeats has no "not detected" state: folding is offered whenever the target can carry a loop,
  // whether or not the file repeats a bar (the file's own loop marker drives the checkbox below it).
  offer(repeats_, true, repeatsAvailable_, "", "midiimport.repeats.unavailable");
  if (loopMarkers_ != nullptr) {
    loopMarkers_->setChecked(loopDetected_);
    loopMarkers_->setEnabled(loopDetected_ && repeatsAvailable_);
  }
  buildTargetLine();
}

void MidiImportDialog::buildTargetLine() {
  const akseq::config::TargetVoiceBudget budget =
      akseq::config::targetVoiceBudget(targetDriverId_);
  // N-SPC targets can be selected but are not a usable MIDI destination yet; their row says why, and the
  // modal must surface that reason instead of silently offering choices the target cannot honour (audit
  // finding).
  auto appendTargetNote = [this]() {
    const akseq::config::TargetEffectCapabilities* capabilities =
        akseq::config::targetEffectCapabilities(targetDriverId_);
    if (capabilities != nullptr && capabilities->midiImportNote[0] != '\0') {
      budget_->setText(budget_->text() + QLatin1Char('\n') +
                       locText("midiimport.target.note",
                               {{"note", capabilities->midiImportNote}}));
    }
    // WHICH SOUND LIBRARY the patch matching uses is NO LONGER a budget line: it has its own row under
    // this card, where the user can change it (docs/160 §160.3) and where its GM coverage is counted.
  };
  const bool over = budget.voices > 0 && analysis_.peakNotes > budget.voices;
  if (budget.voices <= 0) {
    budget_->setText(locText("midiimport.budget.unknown", {{"peak", std::to_string(analysis_.peakNotes)}}));
    appendTargetNote();
    return;
  }
  if (over) {
    budget_->setText(locText("midiimport.budget.over",
                             {{"peak", std::to_string(analysis_.peakNotes)},
                              {"voices", std::to_string(budget.voices)},
                              {"tracks", std::to_string(budget.maxTracks)}}));
    budget_->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.warning.name()));
  } else {
    budget_->setText(locText("midiimport.budget",
                             {{"peak", std::to_string(analysis_.peakNotes)},
                              {"voices", std::to_string(budget.voices)},
                              {"tracks", std::to_string(budget.maxTracks)}}));
  }
  appendTargetNote();
}

QString MidiImportDialog::calibrationSummary() const {
  // Only the channels that OVERRIDE the GM defaults are worth a line; the defaults themselves are stated
  // in midiimport.calibration.defaults below the pane.
  QString out;
  for (const akseq::midi::MidiChannelAnalysis& channel : analysis_.channels) {
    const bool nonDefault = channel.bendSemitones != 2 || channel.modulationDepthCents != 50 ||
                            channel.fineTuneCents != 0 || channel.coarseTuneSemitones != 0;
    if (!nonDefault) continue;
    if (!out.isEmpty()) out += QLatin1Char('\n');
    out += locText("midiimport.calibration.line",
                   {{"channel", std::to_string(channel.channel)},
                    {"bend", std::to_string(channel.bendSemitones)},
                    {"depth", std::to_string(channel.modulationDepthCents)}});
  }
  return out;
}

void MidiImportDialog::applyPreset(int presetIndex) {
  // 0 = Recommended (use what the file declares where the converter supports it), 1 = Match current
  // behaviour (the old merged import: ramp detector, no markers, CC91 as carried, CC 1 dropped).
  const bool recommended = presetIndex == 0;
  if (levels_ != nullptr) levels_->setCurrentIndex(0);  // ramp detector in both presets
  if (reverb_ != nullptr) reverb_->setCurrentIndex(0);   // from the file in both presets
  if (markers_ != nullptr) markers_->setChecked(recommended);
  if (pitch_ != nullptr) {
    pitch_->setCurrentIndex(recommended && pitchSlideDetected_ && pitchSlideAvailable_ ? 1 : 0);
  }
  if (sustain_ != nullptr) {
    sustain_->setCurrentIndex(
        recommended && sustainDetected_ && sustainNativeAvailable_ ? 1 : 0);
  }
  if (aftertouch_ != nullptr) {
    aftertouch_->setCurrentIndex(
        recommended && aftertouchDetected_ && aftertouchAvailable_ ? 1 : 0);
  }
  if (legato_ != nullptr) {
    legato_->setCurrentIndex(recommended && legatoDetected_ && legatoAvailable_ ? 1 : 0);
  }
  if (autoSlur_ != nullptr) {
    autoSlur_->setCurrentIndex(0);  // Auto is the recommendation whenever the target can carry a slur
  }
  if (repeats_ != nullptr) {
    repeats_->setCurrentIndex(recommended && repeatsAvailable_ ? 1 : 0);
    if (loopMarkers_ != nullptr) {
      loopMarkers_->setChecked(recommended && loopDetected_ && repeatsAvailable_);
      loopMarkers_->setEnabled(loopDetected_ && repeatsAvailable_);
    }
    if (minPasses_ != nullptr) {
      minPasses_->setValue(2);
      minPasses_->setEnabled(repeats_->isEnabled() && repeats_->currentIndex() == 1);
    }
  }
  if (vibrato_ != nullptr) {
    if (vibratoDetected_ && vibratoNativeAvailable_) {
      vibrato_->setCurrentIndex(recommended ? 1 : 0);
    } else {
      vibrato_->setCurrentIndex(0);
    }
    const bool native = vibrato_->isEnabled() && vibrato_->currentIndex() == 1;
    if (vibratoDelay_ != nullptr) {
      vibratoDelay_->setCurrentIndex(0);  // detected delay
      vibratoDelay_->setEnabled(native);
      // A disabled row with no tooltip reads as broken. The delay and the depth-follows check inherit the
      // vibrato row's own reason (no CC 1 in the file, or the target has no vibrato command).
      vibratoDelay_->setToolTip(native ? QString() : vibrato_->toolTip());
    }
    if (vibratoCustomDelay_ != nullptr) {
      vibratoCustomDelay_->setEnabled(false);
      vibratoCustomDelay_->setToolTip(vibratoDelay_ != nullptr ? vibratoDelay_->toolTip() : QString());
    }
    if (vibratoDepthFollows_ != nullptr) {
      vibratoDepthFollows_->setChecked(true);
      vibratoDepthFollows_->setEnabled(native);
    }
  }
  readControlsIntoChoices();
}

void MidiImportDialog::readControlsIntoChoices() {
  choices_ = akseq::midi::MidiImportChoices{};
  choices_.levels.law = levels_ != nullptr && levels_->currentIndex() == 1
                            ? akseq::midi::MidiLevelChoice::Law::OneToOne
                            : akseq::midi::MidiLevelChoice::Law::RampDetector;
  choices_.reverb = reverb_ != nullptr && reverb_->currentIndex() == 1
                        ? akseq::midi::MidiEffectChoice::Off
                        : akseq::midi::MidiEffectChoice::Native;
  choices_.importMarkers = markers_ != nullptr && markers_->isChecked();
  if (pitch_ != nullptr) {
    choices_.pitch.how = pitch_->isEnabled() && pitch_->currentIndex() == 1
                             ? akseq::midi::MidiEffectChoice::Native
                             : akseq::midi::MidiEffectChoice::Baked;
  }
  if (sustain_ != nullptr) {
    choices_.sustainPedal = sustain_->isEnabled() && sustain_->currentIndex() == 1
                                ? akseq::midi::MidiEffectChoice::Native
                                : akseq::midi::MidiEffectChoice::Baked;
  }
  if (aftertouch_ != nullptr) {
    choices_.aftertouch = aftertouch_->isEnabled() && aftertouch_->currentIndex() == 1
                              ? akseq::midi::MidiEffectChoice::Native
                              : akseq::midi::MidiEffectChoice::Off;
  }
  if (legato_ != nullptr) {
    choices_.legato = legato_->isEnabled() && legato_->currentIndex() == 1
                          ? akseq::midi::MidiEffectChoice::Native
                          : akseq::midi::MidiEffectChoice::Baked;
  }
  if (autoSlur_ != nullptr) {
    choices_.autoSlur = autoSlur_->isEnabled() && autoSlur_->currentIndex() == 1
                            ? akseq::midi::MidiAutoSlur::Off
                            : akseq::midi::MidiAutoSlur::Auto;
  }
  if (repeats_ != nullptr) {
    choices_.repeats.how = repeats_->isEnabled() && repeats_->currentIndex() == 1
                               ? akseq::midi::MidiEffectChoice::Native
                               : akseq::midi::MidiEffectChoice::Baked;
    choices_.repeats.preferFileMarkers =
        loopMarkers_ != nullptr && loopMarkers_->isEnabled() && loopMarkers_->isChecked();
    if (minPasses_ != nullptr) choices_.repeats.minPasses = minPasses_->value();
  }
  if (vibrato_ != nullptr) {
    choices_.vibrato.how = vibrato_->isEnabled() && vibrato_->currentIndex() == 1
                               ? akseq::midi::MidiEffectChoice::Native
                               : akseq::midi::MidiEffectChoice::Off;
    if (vibratoDelay_ != nullptr) {
      switch (vibratoDelay_->currentIndex()) {
        case 1:
          choices_.vibrato.delayMode = akseq::midi::MidiVibratoChoice::DelayMode::Zero;
          break;
        case 2:
          choices_.vibrato.delayMode = akseq::midi::MidiVibratoChoice::DelayMode::Custom;
          break;
        default:
          choices_.vibrato.delayMode = akseq::midi::MidiVibratoChoice::DelayMode::Detected;
          break;
      }
    }
    if (vibratoCustomDelay_ != nullptr) {
      choices_.vibrato.customDelay = vibratoCustomDelay_->value();
    }
    choices_.vibrato.depthFollowsController =
        vibratoDepthFollows_ == nullptr || vibratoDepthFollows_->isChecked();
  }
  // THE PATCH CATALOGUE THE CONVERSION RESOLVES GM NUMBERS THROUGH (docs/160 §160.3). It is the Sound
  // library row's answer, and the label is what the converter's patch report prints as the catalogue in
  // force — a caller (or a user reading --report) can then tell "the FF7 catalogue matched GM 73 to
  // program 46" from "there was no catalogue, so the GM number was written".
  choices_.patches.source = akseq::midi::MidiPatchChoice::Source::CurrentDocument;
  choices_.patches.sf2Path.clear();
  if (librarySource_ != nullptr) {
    switch (librarySource_->currentIndex()) {
      case 1:
        choices_.patches.source = akseq::midi::MidiPatchChoice::Source::SoundFont;
        choices_.patches.sf2Path = soundFontPath_.toUtf8().toStdString();
        break;
      case 2:
        choices_.patches.source = akseq::midi::MidiPatchChoice::Source::GmOnly;
        break;
      default:
        break;
    }
  }
  choices_.patches.catalogLabel = patchCatalogueLabel().toUtf8().toStdString();
}

QString MidiImportDialog::patchCatalogueLabel() const {
  // ENGLISH DIAGNOSTIC, NOT LOCALIZED UI COPY: the label travels into the conversion report, whose lines
  // are English like every other converter diagnostic (docs/160 §160.2). The note UNDER the row is the
  // localized sentence; this is the name the report quotes.
  if (librarySource_ != nullptr && librarySource_->currentIndex() == 1 && soundFont_ != nullptr) {
    return QStringLiteral("the imported sound library \"%1\"")
        .arg(QString::fromStdString(soundFont_->file.name));
  }
  if (librarySource_ != nullptr && librarySource_->currentIndex() == 2) {
    return QStringLiteral("the General MIDI numbering");
  }
  return currentCatalogueLabel_.isEmpty() ? QStringLiteral("the current instrument list")
                                          : currentCatalogueLabel_;
}

void MidiImportDialog::onLibrarySourceChanged(int index) {
  // A REVERT WRITES THE COMBO, and that write fires this same signal: the guard is what stops a failed
  // pick from re-entering the picker.
  if (libraryRevert_) return;
  if (index < 0 || index == libraryPreviousIndex_) return;
  const int previous = libraryPreviousIndex_;
  const auto revert = [this, previous]() {
    libraryRevert_ = true;
    librarySource_->setCurrentIndex(previous);
    libraryRevert_ = false;
  };
  // ENTRY 2 IS THE STANDARD GM NUMBERING: no file to ask for, just a different catalogue.
  if (index == 2) {
    akseq::midi::MidiAnalysis analysis;
    std::string error;
    if (!akseq::midi::analyzeMidiFile(songPathString(midiFilePath_), gmModel_, targetDriverId_, analysis,
                                      &error)) {
      revert();
      showLibraryFailure(QString::fromStdString(error.empty() ? "MIDI analysis failed" : error));
      return;
    }
    patchModel_ = &gmModel_;
    analysis_ = std::move(analysis);
    libraryPreviousIndex_ = index;
    rebuildDetectedPane();
    rebuildLibraryNote();
    readControlsIntoChoices();
    return;
  }
  if (index != 1) {
    // ENTRY 0: the caller's own catalogue. The analysis was already run with the model the constructor
    // received, but it is re-run anyway: the pane must be a fresh parse of the same file under the
    // catalogue now in force, not the pane from three selections ago.
    akseq::midi::MidiAnalysis analysis;
    std::string error;
    if (!akseq::midi::analyzeMidiFile(songPathString(midiFilePath_), currentModel_, targetDriverId_,
                                      analysis, &error)) {
      revert();
      showLibraryFailure(QString::fromStdString(error.empty() ? "MIDI analysis failed" : error));
      return;
    }
    patchModel_ = &currentModel_;
    analysis_ = std::move(analysis);
    libraryPreviousIndex_ = index;
    rebuildDetectedPane();
    rebuildLibraryNote();
    readControlsIntoChoices();
    return;
  }
  // ENTRY 1: ASK FOR THE SOUNDFONT NOW, inside the modal. A CANCEL IS NOT A FAILURE: the row goes back
  // to the catalogue actually in force and the note keeps its normal sentence.
  const QString path = chooseSoundFontFile(this, locText("midiimport.library.pick"));
  if (path.isEmpty()) {
    revert();
    rebuildLibraryNote();
    return;
  }
  std::string failure;
  std::optional<akseq::sf2::Sf2ImportResult> imported =
      akseq::sf2::importSf2File(songPathString(path), &failure);
  if (!imported.has_value()) {
    revert();
    rebuildLibraryNote();
    showLibraryFailure(QString::fromStdString(
        failure.empty() ? "SoundFont import failed" : failure));
    return;
  }
  std::shared_ptr<const akseq::sf2::Sf2ImportResult> library =
      std::make_shared<const akseq::sf2::Sf2ImportResult>(std::move(*imported));
  // THE RE-ANALYSIS RUNS BEFORE THE LIBRARY IS COMMITTED, so a failure (a truncated file the reader
  // accepted) leaves the previously analysed catalogue and the previous analysis in force together.
  akseq::midi::MidiAnalysis analysis;
  std::string analysisError;
  if (!akseq::midi::analyzeMidiFile(songPathString(midiFilePath_), library->model, targetDriverId_,
                                    analysis, &analysisError)) {
    revert();
    rebuildLibraryNote();
    showLibraryFailure(QString::fromStdString(
        analysisError.empty() ? "MIDI analysis failed" : analysisError));
    return;
  }
  soundFont_ = std::move(library);
  soundFontPath_ = path;
  patchModel_ = &soundFont_->model;
  analysis_ = std::move(analysis);
  libraryPreviousIndex_ = index;
  rebuildDetectedPane();
  rebuildLibraryNote();
  readControlsIntoChoices();
}

void MidiImportDialog::rebuildLibraryNote() {
  if (libraryNote_ == nullptr || librarySource_ == nullptr) return;
  const akseq::config::GmCatalogueSummary summary =
      akseq::config::summarizeGmCatalogue(*patchModel_);
  const int index = librarySource_->currentIndex();
  bool warning = false;
  QString note;
  if (index == 2) {
    note = locText("midiimport.library.note.gm");
  } else if (!summary.usable()) {
    // A CATALOGUE THAT DECLARES NO GM PATCH CANNOT RESOLVE A MIDI IMPORT. Saying it is the honest answer:
    // the alternative is a user wondering why nothing matched.
    note = locText("midiimport.library.note.unsuitable");
    warning = true;
  } else {
    const std::vector<akseq::loc::Substitution> values = {
        {"catalogue", patchCatalogueLabel().toUtf8().toStdString()},
        {"declaring", std::to_string(summary.declaring)},
        {"programs", std::to_string(summary.programs)},
        {"name", soundFont_ != nullptr ? soundFont_->file.name : std::string()},
        {"samples", soundFont_ != nullptr ? std::to_string(soundFont_->file.samples.size())
                                          : std::string("0")},
        {"presets", soundFont_ != nullptr ? std::to_string(soundFont_->file.presets.size())
                                          : std::string("0")},
    };
    note = QString::fromStdString(akseq::loc::tr(
        index == 1 ? "midiimport.library.note.soundfont" : "midiimport.library.note.current",
        std::span<const akseq::loc::Substitution>(values.data(), values.size())));
  }
  libraryNote_->setText(note);
  libraryNote_->setStyleSheet(warning ? QStringLiteral("color: %1;").arg(theme_.warning.name())
                                      : QString());
}

void MidiImportDialog::showLibraryFailure(const QString& detail) {
  if (libraryNote_ == nullptr) return;
  // A FAILED PICK MUST BE SAID OUT LOUD: the row already went back to the catalogue in force, so without
  // this sentence the picker would look like it silently ignored the user.
  libraryNote_->setText(locText("midiimport.library.error", {{"detail", detail.toUtf8().toStdString()}}));
  libraryNote_->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.warning.name()));
}

QString MidiImportDialog::summary() const {
  return QStringLiteral("midiimport: target=%1 preset=%2 levels=%3 reverb=%4 markers=%5 vibrato=%6 "
                        "delay=%7 pitch=%8 sustain=%9 aftertouch=%10 legato=%11 slur=%12 repeats=%13 "
                        "passes=%14 peak=%15 library=%16")
      .arg(fromId(targetDriverId_))
      .arg(preset_ != nullptr ? preset_->currentText() : QString())
      .arg(levels_ != nullptr ? levels_->currentText() : QString())
      .arg(reverb_ != nullptr ? reverb_->currentText() : QString())
      .arg(markers_ != nullptr && markers_->isChecked() ? QStringLiteral("keep")
                                                        : QStringLiteral("drop"))
      .arg(vibrato_ != nullptr ? vibrato_->currentText() : QString())
      .arg(vibratoDelay_ != nullptr ? vibratoDelay_->currentText() : QString())
      .arg(pitch_ != nullptr ? pitch_->currentText() : QString())
      .arg(sustain_ != nullptr ? sustain_->currentText() : QString())
      .arg(aftertouch_ != nullptr ? aftertouch_->currentText() : QString())
      .arg(legato_ != nullptr ? legato_->currentText() : QString())
      .arg(autoSlur_ != nullptr ? autoSlur_->currentText() : QString())
      .arg(repeats_ != nullptr ? repeats_->currentText() : QString())
      .arg(minPasses_ != nullptr ? QString::number(minPasses_->value()) : QString())
      .arg(analysis_.peakNotes)
      .arg(librarySource_ != nullptr ? librarySource_->currentText() : QString());
}

void MidiImportDialog::mousePressEvent(QMouseEvent* event) {
  // The dialog is frameless, so it carries its own drag strip: pressing the header row starts a system
  // move, exactly like the other modals.
  if (event->button() == Qt::LeftButton && event->position().y() < 36.0) {
    if (windowHandle() != nullptr) windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

void MidiImportDialog::showEvent(QShowEvent* event) {
  QDialog::showEvent(event);
  // THE HONEST MINIMUM. The forms measure their rows before the stylesheet's fonts and paddings have
  // been applied, so the dialog's minimumSizeHint understates what the fields really need — opening
  // at that size squeezes the forms, and the squeezed one is whichever card has the most rows
  // (measured 2026-11-04: the presets card's rows at 26px pitch under 32px combos). After the first
  // polish `sizeHint()` reflects the real metrics; pinning the minimum to it makes Qt grow the
  // window instead of squeezing the rows, at first show and at every later resize.
  if (!minimumSizePinned_) {
    minimumSizePinned_ = true;
    setMinimumSize(sizeHint());
  }
  // THE ROW-STATE DUMP (AKSEQ_MIDI_GEO=1), for the "why doesn't this dropdown respond" class of
  // report: a row here can be genuinely inert because the FILE lacks the gesture (docs/153's "a
  // control exists only for a policy the converter implements"), and the difference between
  // deliberate and broken is exactly what this prints — enabled state plus the tooltip that says why.
  if (!qEnvironmentVariableIsEmpty("AKSEQ_MIDI_GEO")) {
    for (QComboBox* combo : findChildren<QComboBox*>()) {
      std::printf("row %-28s %s %s\n", combo->objectName().toUtf8().constData(),
                  combo->isEnabled() ? "enabled" : "DISABLED",
                  combo->toolTip().isEmpty() ? "-" : combo->toolTip().toUtf8().constData());
    }
    std::fflush(stdout);
  }
}

}  // namespace akseq::ui
