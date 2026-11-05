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

#include "akseq/config/driver.h"
#include "akseq/config/target_effects.h"
#include "akseq/driver/registry.h"
#include "akseq/loc/loc.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QWindow>

#include <cstddef>
#include <initializer_list>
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
                                   std::string targetDriverId, const QString& libraryLabel,
                                   QWidget* parent)
    : QDialog(parent), theme_(theme), analysis_(std::move(analysis)),
      targetDriverId_(std::move(targetDriverId)), libraryLabel_(libraryLabel) {
  setWindowTitle(locText("midiimport.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(680);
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

  // ---- file summary --------------------------------------------------------------------------
  auto* summary = new QLabel(
      locText("midiimport.summary",
              {{"format", std::to_string(analysis_.format)},
               {"division", std::to_string(analysis_.division)},
               {"tracks", std::to_string(analysis_.foundTracks)},
               {"channels", std::to_string(analysis_.activeChannels)},
               {"notes", std::to_string(analysis_.noteCount)},
               {"seconds", std::to_string(static_cast<long long>(analysis_.estimatedSeconds))}}),
      this);
  summary->setWordWrap(true);
  summary->setObjectName(QStringLiteral("midiImportSummary"));
  column->addWidget(summary);

  // ---- target driver and its budget -----------------------------------------------------------
  // THE TARGET IS A PICKER (the user, 2026-11-04: "just add to the midi import modal the driver that the
  // user will want to use"). The card's MIDI route can run on a bare launch where no session has ever
  // named a target, and a user importing into an existing session may still want a different machine —
  // so every registered output writer is offered, the id the constructor received is only the INITIAL
  // selection, and the conversion runs for whatever the user settles on. The names are the catalogue's
  // own titles, so the picker cannot drift from what the Song tab calls the same driver.
  auto* targetRow = new QHBoxLayout();
  targetRow->setContentsMargins(0, 0, 0, 0);
  targetRow->setSpacing(metrics::kPadSmall);
  auto* targetLabel = new QLabel(locText("midiimport.target"), this);
  targetLabel->setObjectName(QStringLiteral("formLabel"));
  targetDriver_ = new QComboBox(this);
  targetDriver_->setObjectName(QStringLiteral("midiImportTargetDriver"));
  for (const akseq::driver::OutputDriver* registered : akseq::driver::outputDrivers()) {
    const std::string id(registered->id());
    const akseq::config::MusicSystemDriver* row = akseq::config::driverById(id);
    targetDriver_->addItem(row != nullptr ? QString::fromStdString(akseq::loc::tr(row->title))
                                          : fromId(id),
                           QVariant(QString::fromStdString(id)));
  }
  const int initialTarget = targetDriver_->findData(QVariant(QString::fromStdString(targetDriverId_)));
  targetDriver_->setCurrentIndex(initialTarget >= 0 ? initialTarget : 0);
  targetRow->addWidget(targetLabel);
  targetRow->addWidget(targetDriver_);
  targetRow->addStretch(1);
  column->addLayout(targetRow);

  budget_ = new QLabel(this);
  budget_->setWordWrap(true);
  budget_->setObjectName(QStringLiteral("midiImportBudget"));
  buildTargetLine();
  column->addWidget(budget_);

  // ---- what the file contains -----------------------------------------------------------------
  auto* detectedLabel = new QLabel(locText("midiimport.detected"), this);
  detectedLabel->setObjectName(QStringLiteral("formLabel"));
  column->addWidget(detectedLabel);
  detected_ = new QPlainTextEdit(this);
  detected_->setReadOnly(true);
  detected_->setObjectName(QStringLiteral("midiImportDetected"));
  detected_->setMinimumHeight(150);
  detected_->setMaximumHeight(220);
  {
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
  column->addWidget(detected_);

  // ---- presets and wired choices ---------------------------------------------------------------
  auto* presetRow = new QHBoxLayout();
  presetRow->setContentsMargins(0, 0, 0, 0);
  presetRow->setSpacing(metrics::kPadSmall);
  auto* presetLabel = new QLabel(locText("midiimport.preset"), this);
  presetLabel->setObjectName(QStringLiteral("formLabel"));
  preset_ = new QComboBox(this);
  preset_->setObjectName(QStringLiteral("midiImportPreset"));
  preset_->addItem(locText("midiimport.preset.recommended"));
  preset_->addItem(locText("midiimport.preset.current"));
  presetRow->addWidget(presetLabel);
  presetRow->addWidget(preset_);
  presetRow->addStretch(1);
  column->addLayout(presetRow);

  auto* levelsRow = new QHBoxLayout();
  levelsRow->setContentsMargins(0, 0, 0, 0);
  levelsRow->setSpacing(metrics::kPadSmall);
  auto* levelsLabel = new QLabel(locText("midiimport.levels"), this);
  levelsLabel->setObjectName(QStringLiteral("formLabel"));
  levels_ = new QComboBox(this);
  levels_->setObjectName(QStringLiteral("midiImportLevels"));
  levels_->addItem(locText("midiimport.levels.ramp"));
  levels_->addItem(locText("midiimport.levels.oneToOne"));
  levelsRow->addWidget(levelsLabel);
  levelsRow->addWidget(levels_);
  levelsRow->addStretch(1);
  column->addLayout(levelsRow);

  auto* reverbRow = new QHBoxLayout();
  reverbRow->setContentsMargins(0, 0, 0, 0);
  reverbRow->setSpacing(metrics::kPadSmall);
  auto* reverbLabel = new QLabel(locText("midiimport.reverb"), this);
  reverbLabel->setObjectName(QStringLiteral("formLabel"));
  reverb_ = new QComboBox(this);
  reverb_->setObjectName(QStringLiteral("midiImportReverb"));
  reverb_->addItem(locText("midiimport.reverb.file"));
  reverb_->addItem(locText("midiimport.reverb.off"));
  reverbRow->addWidget(reverbLabel);
  reverbRow->addWidget(reverb_);
  reverbRow->addStretch(1);
  column->addLayout(reverbRow);

  markers_ = new QCheckBox(locText("midiimport.markers"), this);
  markers_->setObjectName(QStringLiteral("midiImportMarkers"));
  column->addWidget(markers_);

  // ---- CC 1 vibrato mapping (docs/153 §153.3) -------------------------------------------------
  // The offer exists only when the file HAS modulation and the target HAS a vibrato command. Anything
  // else would be a control that either does nothing or writes an event the target drops.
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

  auto* vibratoRow = new QHBoxLayout();
  vibratoRow->setContentsMargins(0, 0, 0, 0);
  vibratoRow->setSpacing(metrics::kPadSmall);
  auto* vibratoLabel = new QLabel(locText("midiimport.vibrato"), this);
  vibratoLabel->setObjectName(QStringLiteral("formLabel"));
  vibrato_ = new QComboBox(this);
  vibrato_->setObjectName(QStringLiteral("midiImportVibrato"));
  vibrato_->addItem(locText("midiimport.vibrato.off"));
  vibrato_->addItem(locText("midiimport.vibrato.native"));
  vibratoRow->addWidget(vibratoLabel);
  vibratoRow->addWidget(vibrato_);
  vibratoRow->addStretch(1);
  column->addLayout(vibratoRow);

  auto* delayRow = new QHBoxLayout();
  delayRow->setContentsMargins(0, 0, 0, 0);
  delayRow->setSpacing(metrics::kPadSmall);
  auto* delayLabel = new QLabel(locText("midiimport.vibrato.delay"), this);
  delayLabel->setObjectName(QStringLiteral("formLabel"));
  vibratoDelay_ = new QComboBox(this);
  vibratoDelay_->setObjectName(QStringLiteral("midiImportVibratoDelay"));
  vibratoDelay_->addItem(locText("midiimport.vibrato.delay.detected",
                                 {{"ticks", std::to_string(detectedVibratoDelay_)}}));
  vibratoDelay_->addItem(locText("midiimport.vibrato.delay.zero"));
  vibratoDelay_->addItem(locText("midiimport.vibrato.delay.custom"));
  vibratoCustomDelay_ = new QSpinBox(this);
  vibratoCustomDelay_->setObjectName(QStringLiteral("midiImportVibratoDelayValue"));
  vibratoCustomDelay_->setRange(0, 255);
  vibratoCustomDelay_->setValue(detectedVibratoDelay_);
  vibratoCustomDelay_->setEnabled(false);
  delayRow->addWidget(delayLabel);
  delayRow->addWidget(vibratoDelay_);
  delayRow->addWidget(vibratoCustomDelay_);
  delayRow->addStretch(1);
  column->addLayout(delayRow);

  vibratoDepthFollows_ = new QCheckBox(locText("midiimport.vibrato.depthFollows"), this);
  vibratoDepthFollows_->setObjectName(QStringLiteral("midiImportVibratoDepthFollows"));
  vibratoDepthFollows_->setChecked(true);
  column->addWidget(vibratoDepthFollows_);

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

  // ---- pitch slides (docs/153 §153.3) ---------------------------------------------------------
  // Same rule as vibrato: offered only when the file has a detected slide gesture and the target has a
  // pitch-slide command of its own.
  auto* pitchRow = new QHBoxLayout();
  pitchRow->setContentsMargins(0, 0, 0, 0);
  pitchRow->setSpacing(metrics::kPadSmall);
  auto* pitchLabel = new QLabel(locText("midiimport.pitch"), this);
  pitchLabel->setObjectName(QStringLiteral("formLabel"));
  pitch_ = new QComboBox(this);
  pitch_->setObjectName(QStringLiteral("midiImportPitch"));
  pitch_->addItem(locText("midiimport.pitch.instant"));
  pitch_->addItem(locText("midiimport.pitch.slide"));
  pitchRow->addWidget(pitchLabel);
  pitchRow->addWidget(pitch_);
  pitchRow->addStretch(1);
  column->addLayout(pitchRow);

  // ---- sustain pedal, aftertouch, legato (docs/153 §153.3) -------------------------------------
  auto* sustainRow = new QHBoxLayout();
  sustainRow->setContentsMargins(0, 0, 0, 0);
  sustainRow->setSpacing(metrics::kPadSmall);
  auto* sustainLabel = new QLabel(locText("midiimport.sustain"), this);
  sustainLabel->setObjectName(QStringLiteral("formLabel"));
  sustain_ = new QComboBox(this);
  sustain_->setObjectName(QStringLiteral("midiImportSustain"));
  sustain_->addItem(locText("midiimport.sustain.baked"));
  sustain_->addItem(locText("midiimport.sustain.events"));
  sustainRow->addWidget(sustainLabel);
  sustainRow->addWidget(sustain_);
  sustainRow->addStretch(1);
  column->addLayout(sustainRow);

  auto* aftertouchRow = new QHBoxLayout();
  aftertouchRow->setContentsMargins(0, 0, 0, 0);
  aftertouchRow->setSpacing(metrics::kPadSmall);
  auto* aftertouchLabel = new QLabel(locText("midiimport.aftertouch"), this);
  aftertouchLabel->setObjectName(QStringLiteral("formLabel"));
  aftertouch_ = new QComboBox(this);
  aftertouch_->setObjectName(QStringLiteral("midiImportAftertouch"));
  aftertouch_->addItem(locText("midiimport.aftertouch.off"));
  aftertouch_->addItem(locText("midiimport.aftertouch.expression"));
  aftertouchRow->addWidget(aftertouchLabel);
  aftertouchRow->addWidget(aftertouch_);
  aftertouchRow->addStretch(1);
  column->addLayout(aftertouchRow);

  auto* legatoRow = new QHBoxLayout();
  legatoRow->setContentsMargins(0, 0, 0, 0);
  legatoRow->setSpacing(metrics::kPadSmall);
  auto* legatoLabel = new QLabel(locText("midiimport.legato"), this);
  legatoLabel->setObjectName(QStringLiteral("formLabel"));
  legato_ = new QComboBox(this);
  legato_->setObjectName(QStringLiteral("midiImportLegato"));
  legato_->addItem(locText("midiimport.legato.baked"));
  legato_->addItem(locText("midiimport.legato.slur"));
  legatoRow->addWidget(legatoLabel);
  legatoRow->addWidget(legato_);
  legatoRow->addStretch(1);
  column->addLayout(legatoRow);

  // ---- repeated bars and the file's song loop (docs/153 §153.6) --------------------------------
  auto* repeatsRow = new QHBoxLayout();
  repeatsRow->setContentsMargins(0, 0, 0, 0);
  repeatsRow->setSpacing(metrics::kPadSmall);
  auto* repeatsLabel = new QLabel(locText("midiimport.repeats"), this);
  repeatsLabel->setObjectName(QStringLiteral("formLabel"));
  repeats_ = new QComboBox(this);
  repeats_->setObjectName(QStringLiteral("midiImportRepeats"));
  repeats_->addItem(locText("midiimport.repeats.baked"));
  repeats_->addItem(locText("midiimport.repeats.fold"));
  repeatsRow->addWidget(repeatsLabel);
  repeatsRow->addWidget(repeats_);
  repeatsRow->addStretch(1);
  column->addLayout(repeatsRow);

  auto* passesRow = new QHBoxLayout();
  passesRow->setContentsMargins(0, 0, 0, 0);
  passesRow->setSpacing(metrics::kPadSmall);
  auto* passesLabel = new QLabel(locText("midiimport.repeats.passes"), this);
  passesLabel->setObjectName(QStringLiteral("formLabel"));
  minPasses_ = new QSpinBox(this);
  minPasses_->setObjectName(QStringLiteral("midiImportRepeatsPasses"));
  minPasses_->setRange(2, 8);
  minPasses_->setValue(2);
  passesRow->addWidget(passesLabel);
  passesRow->addWidget(minPasses_);
  passesRow->addStretch(1);
  column->addLayout(passesRow);

  loopMarkers_ = new QCheckBox(locText("midiimport.repeats.markers"), this);
  loopMarkers_->setObjectName(QStringLiteral("midiImportRepeatsMarkers"));
  column->addWidget(loopMarkers_);

  auto* calibrationNote = new QLabel(locText("midiimport.calibration.defaults"), this);
  calibrationNote->setWordWrap(true);
  calibrationNote->setObjectName(QStringLiteral("midiImportCalibrationNote"));
  column->addWidget(calibrationNote);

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
  applyPreset(0);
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
    // Which sound library the patch matching will use (docs/153 §153.7): without this line the user
    // cannot tell whether the imported SF2 catalog is in force or the built-in instrument list.
    if (!libraryLabel_.isEmpty()) {
      budget_->setText(budget_->text() + QLatin1Char('\n') +
                       locText("midiimport.library",
                               {{"library", libraryLabel_.toStdString()}}));
    }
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
    }
    if (vibratoCustomDelay_ != nullptr) vibratoCustomDelay_->setEnabled(false);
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
}

QString MidiImportDialog::summary() const {
  return QStringLiteral("midiimport: target=%1 preset=%2 levels=%3 reverb=%4 markers=%5 vibrato=%6 "
                        "delay=%7 pitch=%8 sustain=%9 aftertouch=%10 legato=%11 repeats=%12 "
                        "passes=%13 peak=%14")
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
      .arg(repeats_ != nullptr ? repeats_->currentText() : QString())
      .arg(minPasses_ != nullptr ? QString::number(minPasses_->value()) : QString())
      .arg(analysis_.peakNotes);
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

}  // namespace akseq::ui
