#include "export_dialog.h"

#include "akseq/config/driver.h"
#include "akseq/codec/snes/snes_export_base.h"  // the reference snapshot the app supplies itself
#include "akseq/driver/driver_repository.h"
#include "akseq/driver/registry.h"
#include "akseq/loc/loc.h"
#include "aram_pane.h"
#include "dialog_chrome.h"
#include "io_dialogs.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QComboBox>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace akseq::ui {

namespace {

QString text(const char* key) { return QString::fromStdString(akseq::loc::tr(key)); }

// The same bridge WITH SUBSTITUTIONS, so the sentences below read like the words on screen at the point of
// use and the named placeholders stay visible (docs/07 §7.3).
QString text(const char* key, std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

// "487K" / "64K" - the same KiB convention the ARAM pane and the Songs card print (`aram_pane.cpp`'s `asK`),
// so the modal cannot quote a different unit next to a pane that says `487K`.
QString asK(long long bytes) {
  if (bytes < 0) bytes = 0;
  if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
  return QStringLiteral("%1K").arg((bytes + 512) / 1024);
}

QSpinBox* makeSeconds(QWidget* parent, double value, int maxSeconds) {
  auto* s = new QSpinBox(parent);
  s->setRange(0, maxSeconds);
  s->setValue(static_cast<int>(value + 0.5));
  s->setSuffix(text("export.secondsSuffix"));
  s->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  s->setFixedWidth(110);
  return s;
}

// THE FORMAT THE CHOSEN WRITER ACTUALLY PRODUCES (docs/87 §1, the user's report: "The export modal needs
// to show 'SPC' instead of 'PSF' when exporting in FF4 5 or 6 drivers"). The SNES output drivers — the
// AKAO SNES generations AND the N-SPC/Suzuki SPC700 writers — return a complete SPC700 snapshot
// (`OutputForm::SpcSnapshot`), not a PSF container, so the modal must call the format SPC.
// MEASURED 2026-11-12 (the io-driver audit): the version-family test here answered None for
// NinSpcSpc700/SuzukiSnes (deliberately — they are not AKAO), so an actraiser/actraiser2/smw/sd2/sd3/
// smrpg target was labelled PSF and offered the PSF save filter for what is an .spc file. The writer
// identity is the registry's own `isSnesWriterDriverId` — the one list the shell's export dispatch
// keys on — so the label and the dispatch cannot disagree again.
bool driverWritesSpc(const QString& driverId) {
  if (driverId.isEmpty()) return false;
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(driverId.toStdString());
  return driver != nullptr && akseq::config::isSnesWriterDriverId(driver->id());
}

// THE IMPULSE TRACKER WRITER PRODUCES A COMPLETE MODULE FILE, not a PSF (docs/138, `OutputForm::ModuleFile`),
// so the modal must call the format "IT MODULE" for the same reason the user gave for the SPC writers:
// "The export modal needs to show 'SPC' instead of 'PSF' when exporting in FF4 5 or 6 drivers". The predicate
// is the registered driver's id, the same fact the shell's export branch keys on.
bool driverWritesModule(const QString& driverId) {
  if (driverId.isEmpty()) return false;
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(driverId.toStdString());
  return driver != nullptr && driver->id() == "it";
}

// THE GENESIS-FAMILY WRITER produces a complete VGM 1.71 register log, not a PSF.  Its label follows the same
// registered-driver identity as SPC/IT so a tab cannot name a container the bytes are not in.
bool driverWritesVgm(const QString& driverId) {
  if (driverId.isEmpty()) return false;
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(driverId.toStdString());
  return driver != nullptr &&
         (driver->id() == "genesis" || driver->id() == "segacd" || driver->id() == "genesis32x" ||
          driver->id() == "segacd32x");
}

// THE OTHER TWO NON-PSF NATIVE FORMATS, named by the writer that actually produces them: FFX emits a
// complete PSF2 container, and the N64 writer emits a cartridge sequence file (.m64/.aseq), not a PSF.
bool driverWritesPsf2(const QString& driverId) {
  if (driverId.isEmpty()) return false;
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(driverId.toStdString());
  return driver != nullptr && driver->id() == "ffx";
}

bool driverWritesN64Sequence(const QString& driverId) {
  if (driverId.isEmpty()) return false;
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(driverId.toStdString());
  return driver != nullptr && driver->id() == "n64";
}

// Only OutputForm::Overlay writers (FF8) actually choose between a _lib MiniPSF and a standalone
// self-contained PSF; FF9 is always self-contained, FF7 decides automatically from bank rewrites,
// and SPC/IT/PSF2/N64/MID/WAV never read the checkbox.
bool driverSupportsSelfContainedToggle(const QString& driverId) {
  if (driverId.isEmpty()) return false;
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(driverId.toStdString());
  return driver != nullptr && driver->id() == "ff8";
}

}  // namespace

// =============================================================================================
// THE HARDWARE-LIMIT MODAL (docs/87 Section 3)
// =============================================================================================
//
// The user: "If a song exports that is within memory limits, it should still work, but open a modal that warns
// that it cannot export more than 8 channels and it should only take the first 8 tracks. There can be an option
// that asks the user if they want to consolidate the tracks as best it can."
//
// So this is a WARNING, not a refusal: the answer `FirstTracks` exports the song. What makes it actionable is
// the consolidation checkbox, and it is off by default because the user asked for an option — silently merging
// their tracks would be a different song.
bool ExportLimitDialog::warnsFor(int channelBudget, int trackCount, long long estimatedAramBytes,
                                 long long aramLimitBytes) {
  // MORE TRACKS THAN THE TARGET CAN SOUND is the modal's main case. It is deliberately limited to a target
  // with FEWER than the PlayStation's 24 voices (the SNES S-DSP's 8, the SPC export's ceiling): the user's
  // request is about "more than 8 channels", and the FF7 host-image writer already REFUSES a kept-track model
  // above 24 through the encoder's own check — warning that it would "take the first 24" and then failing
  // would be two different answers to one question.
  if (channelBudget > 0 && channelBudget != 24 && trackCount > channelBudget) return true;
  // AND THE MEMORY HALF, with the same predicate the ARAM readout colours itself by — so the modal opens
  // exactly when a surface would already be showing red rather than inventing a second threshold.
  return aramBudgetState(estimatedAramBytes, aramLimitBytes) == AramBudgetState::OverLimit;
}

ExportLimitDialog::ExportLimitDialog(const Theme& theme, int channelBudget, int trackCount,
                                     long long estimatedAramBytes, long long aramLimitBytes, QWidget* parent)
    : QDialog(parent),
      theme_(theme),
      channelBudget_(channelBudget),
      trackCount_(trackCount),
      estimatedAramBytes_(estimatedAramBytes),
      aramLimitBytes_(aramLimitBytes) {
  setWindowTitle(text(kTitleKey));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(560);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 18, 18, 18);
  column->setSpacing(12);

  // ---- header: the title and the close button, the same strip every modal here uses ----
  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(14, 12, 14, 12);
  headerLayout->setSpacing(4);
  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);
  auto* headerTitle = new QLabel(text(kTitleKey), headerFrame);
  headerTitle->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(headerTitle);
  titleRow->addStretch(1);
  titleRow->addWidget(makeModalCloseButton(this));
  headerLayout->addLayout(titleRow);
  column->addWidget(headerFrame);

  // ---- what cannot be written ----
  auto* card = new QFrame(this);
  card->setObjectName(QStringLiteral("dialogCard"));
  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(16, 14, 16, 14);
  cardLayout->setSpacing(10);

  // THE CHANNEL SENTENCE IS THE RED ONE: shown only when tracks actually exceed the target's channel budget.
  if (channelBudget_ > 0 && trackCount_ > channelBudget_) {
    auto* channelNote = new QLabel(
        text(kChannelsKey, {{"budget", std::to_string(channelBudget)},
                            {"tracks", std::to_string(trackCount)}}),
        card);
    channelNote->setObjectName(QStringLiteral("exportLimitChannels"));
    channelNote->setWordWrap(true);
    channelNote->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;").arg(theme_.danger.name()));
    cardLayout->addWidget(channelNote);
  }

  // THE MEMORY SENTENCE, when the song is OVER the target's budget. Classified with the SAME
  // `aramBudgetState` the ARAM readout uses, so the modal and the meter cannot disagree about whether this
  // song is over; only `OverLimit` is shown because the sentence says "over", and a near-limit song (the
  // readout's yellow state) is within the budget and needs no warning.
  const AramBudgetState memoryState = aramBudgetState(estimatedAramBytes_, aramLimitBytes_);
  if (aramLimitBytes_ > 0 && memoryState == AramBudgetState::OverLimit) {
    auto* memoryNote = new QLabel(text(kMemoryKey, {{"used", asK(estimatedAramBytes_).toStdString()},
                                                   {"limit", asK(aramLimitBytes_).toStdString()}}),
                                  card);
    memoryNote->setWordWrap(true);
    memoryNote->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;").arg(theme_.danger.name()));
    cardLayout->addWidget(memoryNote);
  }

  // THE CONSOLIDATION OPTION. Hidden when there is nothing to consolidate (a memory-only warning on a song
  // whose tracks already fit), because a checkbox that cannot change the output is a control that lies.
  if (trackCount_ > channelBudget_ && channelBudget_ > 0) {
    consolidate_ = new QCheckBox(text(kConsolidateKey), card);
    consolidate_->setObjectName(QStringLiteral("exportLimitConsolidate"));
    consolidate_->setChecked(false);  // DEFAULT OFF: the user asked for an option, not for merged tracks
    cardLayout->addWidget(consolidate_);
    auto* hint = new QLabel(text(kConsolidateHintKey, {{"budget", std::to_string(channelBudget)}}), card);
    hint->setWordWrap(true);
    hint->setObjectName(QStringLiteral("openCardDesc"));
    cardLayout->addWidget(hint);
  }

  // WHAT IS NOT LOST: playback keeps every track; only the file being written is limited.
  auto* note = new QLabel(text(kNoteKey), card);
  note->setWordWrap(true);
  note->setObjectName(QStringLiteral("openCardDesc"));
  cardLayout->addWidget(note);

  column->addWidget(card);

  // ---- the answer ----
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  auto* okBtn = buttons->button(QDialogButtonBox::Ok);
  okBtn->setText(text("dialog.ok"));
  okBtn->setObjectName(QStringLiteral("primaryButton"));
  okBtn->setDefault(true);
  buttons->button(QDialogButtonBox::Cancel)->setText(text("dialog.cancel"));
  connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
    // The two export answers differ ONLY by the checkbox, so a ticked box is the consolidation request; an
    // unticked one is the user's "just take the first tracks", which is the sentence the modal led with.
    decision_ = (consolidate_ != nullptr && consolidate_->isChecked()) ? ExportLimitDecision::Consolidate
                                                                       : ExportLimitDecision::FirstTracks;
    accept();
  });
  connect(buttons, &QDialogButtonBox::rejected, this, [this]() {
    decision_ = ExportLimitDecision::Cancel;
    reject();
  });
  column->addWidget(buttons);
}

bool ExportLimitDialog::consolidateChecked() const {
  return consolidate_ != nullptr && consolidate_->isChecked();
}

QString ExportLimitDialog::summary() const {
  const char* decision = decision_ == ExportLimitDecision::Cancel
                             ? "cancel"
                             : decision_ == ExportLimitDecision::Consolidate ? "consolidate" : "first-tracks";
  return QStringLiteral("export limit  tracks %1 / channels %2  aram %3 / %4  answer %5")
      .arg(trackCount_)
      .arg(channelBudget_)
      .arg(estimatedAramBytes_)
      .arg(aramLimitBytes_)
      .arg(QString::fromLatin1(decision));
}

double ExportDialog::defaultFadeFor(double lengthSeconds) {
  // A FADE IS ONLY MEANINGFUL ON SOMETHING THAT LOOPS. A song with a declared length that ends on its own is
  // already complete, and giving it a fade would cut its last bar off — so the rule is "fade only the ones that
  // need it", with the length as the signal that a file has an ending at all.
  //
  // Four seconds is the usual broadcast tail and is short enough not to swallow a short cue; it is capped at an
  // eighth of the song so a twelve-second cue does not spend a third of itself fading.
  if (lengthSeconds <= 0.0) return 0.0;
  const double eighth = lengthSeconds / 8.0;
  return std::floor(std::min(4.0, std::max(0.0, eighth)) * 10.0 + 0.5) / 10.0;
}

// =================================================================================================
// THE MID/SF2 ADVANCED OPTIONS POPUP (docs/205). Eight controls, no scroll area, one summary line.
// =================================================================================================
MidiSf2OptionsDialog::MidiSf2OptionsDialog(const Theme& theme,
                                           const akseq::exporter::MidiSf2ExportOptions& current,
                                           QWidget* parent)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(text(kTitleKey));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(560);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 18, 18, 18);
  column->setSpacing(12);

  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(14, 12, 14, 12);
  headerLayout->setSpacing(4);
  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);
  auto* titleLabel = new QLabel(text(kTitleKey), headerFrame);
  titleLabel->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(titleLabel);
  titleRow->addStretch(1);
  titleRow->addWidget(makeModalCloseButton(this));
  headerLayout->addLayout(titleRow);
  auto* hint = new QLabel(text(kHintKey), headerFrame);
  hint->setWordWrap(true);
  hint->setObjectName(QStringLiteral("openCardDesc"));
  headerLayout->addWidget(hint);
  column->addWidget(headerFrame);

  auto* card = new QFrame(this);
  card->setObjectName(QStringLiteral("dialogCard"));
  auto* grid = new QGridLayout(card);
  grid->setContentsMargins(16, 14, 16, 14);
  grid->setHorizontalSpacing(12);
  grid->setVerticalSpacing(8);
  grid->setColumnStretch(1, 1);

  vibrato_ = new QComboBox(card);
  vibrato_->setObjectName(QStringLiteral("exportMidiVibrato"));
  vibrato_->addItem(text(kModulationKey), static_cast<int>(akseq::exporter::VibratoBake::Modulation));
  vibrato_->addItem(text(kWheelKey), static_cast<int>(akseq::exporter::VibratoBake::PitchWheel));
  vibrato_->setCurrentIndex(current.vibrato == akseq::exporter::VibratoBake::PitchWheel ? 1 : 0);
  grid->addWidget(new QLabel(text(kVibratoKey), card), 0, 0);
  grid->addWidget(vibrato_, 0, 1);

  bendRange_ = new QDoubleSpinBox(card);
  bendRange_->setObjectName(QStringLiteral("exportMidiBendRange"));
  bendRange_->setRange(1.0, 96.0);
  bendRange_->setDecimals(0);
  bendRange_->setValue(std::clamp(current.pitchBendRangeSemitones, 1.0, 96.0));
  bendRange_->setSuffix(QStringLiteral(" ") + text(kBendRangeSuffixKey));
  grid->addWidget(new QLabel(text(kBendRangeKey), card), 1, 0);
  grid->addWidget(bendRange_, 1, 1);

  percussion_ = new QComboBox(card);
  percussion_->setObjectName(QStringLiteral("exportMidiPercussion"));
  percussion_->addItem(text(MidiSf2OptionsDialog::kPercussionDrumKey), 0);
  percussion_->addItem(text(MidiSf2OptionsDialog::kPercussionTrackKey), 1);
  percussion_->setCurrentIndex(current.percussionOnDrumChannel ? 0 : 1);
  percussion_->setToolTip(text(MidiSf2OptionsDialog::kPercussionKey));
  grid->addWidget(new QLabel(text(MidiSf2OptionsDialog::kPercussionKey), card), 2, 0);
  grid->addWidget(percussion_, 2, 1);

  const auto addCheck = [&](int row, const char* key, bool checked) {
    auto* box = new QCheckBox(text(key), card);
    box->setChecked(checked);
    grid->addWidget(box, row, 0, 1, 2);
    return box;
  };
  slurs_ = addCheck(3, kSlursKey, current.slursToPitchWheel);
  slides_ = addCheck(4, kSlidesKey, current.bakePitchSlides);
  envelopes_ = addCheck(5, kEnvelopesKey, current.envelopesIntoSf2);
  velocity_ = addCheck(6, kVelocityKey, current.translateVelocity);
  volumeSlides_ = addCheck(7, kVolumeSlidesKey, current.volumeSlidesToExpression);
  gmEffects_ = addCheck(8, kGmEffectsKey, current.effectsToGmCc);
  loopMarkers_ = addCheck(9, kLoopMarkersKey, current.loopMarkers);
  // ROW 10: THE CONSOLIDATION MODE, OFF BY DEFAULT. It changes the file's track layout, so the user asked for it
  // as a choice rather than as the writer's new default. A labelled combo matches the Percussion row above: the
  // rows below it are full-width checkboxes, and a label in column 0 with the control in column 1 keeps the grid
  // from clipping either the long Off/PackIdle captions or the dialog's right edge.
  consolidation_ = new QComboBox(card);
  consolidation_->setObjectName(QStringLiteral("exportMidiConsolidation"));
  const struct {
    const char* key;
    akseq::exporter::ConsolidationMode mode;
  } consolidationItems[] = {
      {kConsolidationOffKey, akseq::exporter::ConsolidationMode::Off},
      {kConsolidationPackIdleKey, akseq::exporter::ConsolidationMode::PackIdle},
      {kConsolidationMatchVolumePanKey, akseq::exporter::ConsolidationMode::MatchVolumePan},
      {kConsolidationSameInstrumentKey, akseq::exporter::ConsolidationMode::SameInstrument},
  };
  for (const auto& item : consolidationItems) {
    consolidation_->addItem(text(item.key), static_cast<int>(item.mode));
  }
  const int consolidationIndex =
      consolidation_->findData(static_cast<int>(current.consolidation));
  consolidation_->setCurrentIndex(consolidationIndex >= 0 ? consolidationIndex : 0);
  consolidation_->setToolTip(text(kConsolidationKey));
  grid->addWidget(new QLabel(text(kConsolidationKey), card), 10, 0);
  grid->addWidget(consolidation_, 10, 1);
  column->addWidget(card);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  buttons->button(QDialogButtonBox::Ok)->setText(text("dialog.ok"));
  buttons->button(QDialogButtonBox::Ok)->setObjectName(QStringLiteral("primaryButton"));
  buttons->button(QDialogButtonBox::Ok)->setDefault(true);
  buttons->button(QDialogButtonBox::Cancel)->setText(text("dialog.cancel"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
}

akseq::exporter::MidiSf2ExportOptions MidiSf2OptionsDialog::options() const {
  akseq::exporter::MidiSf2ExportOptions out;
  out.vibrato = vibrato_ != nullptr && vibrato_->currentIndex() == 1
                    ? akseq::exporter::VibratoBake::PitchWheel
                    : akseq::exporter::VibratoBake::Modulation;
  if (bendRange_ != nullptr) out.pitchBendRangeSemitones = bendRange_->value();
  out.slursToPitchWheel = slurs_ != nullptr && slurs_->isChecked();
  out.bakePitchSlides = slides_ != nullptr && slides_->isChecked();
  out.envelopesIntoSf2 = envelopes_ != nullptr && envelopes_->isChecked();
  out.translateVelocity = velocity_ != nullptr && velocity_->isChecked();
  out.volumeSlidesToExpression = volumeSlides_ != nullptr && volumeSlides_->isChecked();
  out.effectsToGmCc = gmEffects_ != nullptr && gmEffects_->isChecked();
  out.loopMarkers = loopMarkers_ != nullptr && loopMarkers_->isChecked();
  if (consolidation_ != nullptr) {
    const int mode = consolidation_->currentData().toInt();
    if (mode >= static_cast<int>(akseq::exporter::ConsolidationMode::Off) &&
        mode <= static_cast<int>(akseq::exporter::ConsolidationMode::SameInstrument)) {
      out.consolidation = static_cast<akseq::exporter::ConsolidationMode>(mode);
    }
  }
  out.percussionOnDrumChannel = percussion_ == nullptr || percussion_->currentIndex() == 0;
  return out;
}

QString MidiSf2OptionsDialog::summary() const { return summaryFor(options()); }

QString MidiSf2OptionsDialog::summaryFor(const akseq::exporter::MidiSf2ExportOptions& options) {
  const std::string vibrato = options.vibrato == akseq::exporter::VibratoBake::PitchWheel
                                  ? std::string(akseq::loc::tr("export.midi.vibrato.short.wheel"))
                                  : std::string(akseq::loc::tr("export.midi.vibrato.short.modulation"));
  const char* consolidationKey = kConsolidationShortOffKey;
  switch (options.consolidation) {
    case akseq::exporter::ConsolidationMode::PackIdle:
      consolidationKey = kConsolidationShortPackIdleKey;
      break;
    case akseq::exporter::ConsolidationMode::MatchVolumePan:
      consolidationKey = kConsolidationShortMatchVolumePanKey;
      break;
    case akseq::exporter::ConsolidationMode::SameInstrument:
      consolidationKey = kConsolidationShortSameInstrumentKey;
      break;
    case akseq::exporter::ConsolidationMode::Off:
      break;
  }
  return text(kSummaryKey,
              {{"vibrato", vibrato},
               {"range", std::to_string(static_cast<int>(std::lround(
                             std::clamp(options.pitchBendRangeSemitones, 1.0, 96.0))))},
               {"consolidation", std::string(akseq::loc::tr(consolidationKey))}});
}

ExportDialog::ExportDialog(const Theme& theme, const QString& songTitle, const QString& songSystem,
                           double lengthSeconds, const QString& outputDriverId,
                           const akseq::exporter::MidiSf2ExportOptions& midiOptions, QWidget* parent,
                           const akseq::hub::HubScore* hubScore)
    : QDialog(parent),
      theme_(theme),
      outputDriverId_(outputDriverId),
      readOnly_(akseq::driver::driverIsReadOnly(outputDriverId.toStdString()) ||
                akseq::driver::outputDriverById(outputDriverId.toStdString()) == nullptr),
      hubScore_(hubScore),
      midiSf2Options_(midiOptions) {
  setWindowTitle(text("export.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(520);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 18, 18, 18);
  column->setSpacing(12);

  // ---- HEADER CARD ----
  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(14, 12, 14, 12);
  headerLayout->setSpacing(4);

  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);

  auto* headerTitle = new QLabel(text("export.title"), headerFrame);
  headerTitle->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(headerTitle);
  titleRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  titleRow->addWidget(closeBtn);

  headerLayout->addLayout(titleRow);

  // THE HEADER SENTENCE NAMES THE FORMAT, so it is retitled with the tab (the SPC writer needs no PSF
  // source file; see `syncFormatLabels`). Held as a member because it changes with the output driver.
  note_ = new QLabel(text("export.note"), headerFrame);
  note_->setWordWrap(true);
  note_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  note_->setObjectName(QStringLiteral("openCardDesc"));
  headerLayout->addWidget(note_);

  column->addWidget(headerFrame);

  // ---- THE FORMAT TABS ----
  tabs_ = new QTabWidget(this);
  tabs_->setObjectName(QStringLiteral("exportFormatTabs"));
  // THESE TABS ARE FORMAT SELECTORS, NOT PAGES. The chosen format's explanation is the header sentence
  // (`note_`) and every option lives in the settings card below. An empty QTabWidget page still paints the
  // stylesheet's pane (padding + border), and its height varied with the current tab — the user's "varying
  // heights for the box under the tabs ... is text supposed to be there?". Collapse the pane completely:
  // zero-height pages and no pane frame/surface, so the tab bar sits directly above the settings card.
  tabs_->setStyleSheet(QStringLiteral(
      "QTabWidget::pane { border: none; background: transparent; padding: 0; margin: 0; }"
      "QTabWidget > QStackedWidget { background: transparent; }"
      "QDialog QTabWidget > QStackedWidget > QWidget { background: transparent; }"));
  const auto addFormatTab = [this](const char* key, ExportFormat format) {
    auto* page = new QWidget(tabs_);
    page->setFixedHeight(0);
    page->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    tabs_->addTab(page, text(key));
    tabs_->tabBar()->setTabData(tabs_->count() - 1, static_cast<int>(format));
  };
  // A READ-ONLY OUTPUT DRIVER HAS NO NATIVE WRITER, so its native PSF/SPC/IT tab is not offered at all.
  // MID/SF2 and WAV are format-independent and remain available from the song document / renderer.
  if (!readOnly_) addFormatTab("export.tab.psf", ExportFormat::Psf);
  addFormatTab("export.tab.mid", ExportFormat::MidiSf2);
  addFormatTab("export.tab.wav", ExportFormat::Wav);
  tabs_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  column->addWidget(tabs_);

  // ---- METADATA & SETTINGS CARD ----
  auto* formCard = new QFrame(this);
  formCard->setObjectName(QStringLiteral("dialogCard"));
  auto* formCardLayout = new QVBoxLayout(formCard);
  formCardLayout->setContentsMargins(16, 14, 16, 14);
  formCardLayout->setSpacing(8);

  form_ = new QFormLayout();
  form_->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
  form_->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
  form_->setSpacing(8);

  title_ = new QLineEdit(songTitle, formCard);
  title_->setObjectName(QStringLiteral("exportTitle"));
  form_->addRow(text("export.meta.title"), title_);

  artist_ = new QLineEdit(formCard);
  artist_->setObjectName(QStringLiteral("exportArtist"));
  artist_->setPlaceholderText(text("export.meta.artistPlaceholder"));
  form_->addRow(text("export.meta.artist"), artist_);

  comment_ = new QLineEdit(formCard);
  comment_->setObjectName(QStringLiteral("exportComment"));
  form_->addRow(text("export.meta.comment"), comment_);

  system_ = new QLabel(songSystem, formCard);
  system_->setObjectName(QStringLiteral("openCardBadge"));
  form_->addRow(text("export.meta.system"), system_);

  selfContainedCheck_ = new QCheckBox(QStringLiteral("Export as self-contained standalone file"), formCard);
  selfContainedCheck_->setObjectName(QStringLiteral("exportSelfContained"));
  selfContainedCheck_->setChecked(true);
  selfContainedCheck_->setToolTip(QStringLiteral(
      "Embeds driver and custom instruments into a single playable file (no missing _lib errors)"));
  form_->addRow(QString(), selfContainedCheck_);

  lockWarning_ = new QLabel(formCard);
  lockWarning_->setObjectName(QStringLiteral("exportLockWarning"));
  lockWarning_->setWordWrap(true);
  lockWarning_->setStyleSheet(
      QStringLiteral("color: %1; font-size: " AKSEQ_QSS_PX_11 "; margin-top: 4px;").arg(theme_.caution.name()));
  lockWarning_->setVisible(false);
  form_->addRow(QString(), lockWarning_);

  // NO OUTPUT-DRIVER PICKER. The user's 2026-10-19 report: "in the export window 'Final Fantasy IV' has a
  // drop down. Why is Music System and Output driver listed? that is an artifact I don't want there. The
  // export of this song will be whatever driver is currently loaded." The Music-system row above names the
  // loaded driver; the writer is the session's target, fixed for this dialog, so a second control that can
  // disagree with it is removed rather than hidden. `outputDriverId_` is the id this dialog was built with.
  syncFormatLabels();

  length_ = makeSeconds(formCard, lengthSeconds, 3600);
  length_->setObjectName(QStringLiteral("exportLength"));
  form_->addRow(text("export.length"), length_);
  fade_ = makeSeconds(formCard, defaultFadeFor(lengthSeconds), 600);
  fade_->setObjectName(QStringLiteral("exportFadeout"));
  form_->addRow(text("export.fadeout"), fade_);

  includeSf2_ = new QCheckBox(text("export.includeSf2"), formCard);
  includeSf2_->setObjectName(QStringLiteral("exportIncludeSf2"));
  includeSf2_->setChecked(true);
  form_->addRow(QString(), includeSf2_);

  // THE ADVANCED OPTIONS LIVE IN THEIR OWN POPUP (docs/205). The user: "I don't want a scrolling modal so if it
  // makes more sense to add these extra options to another popup modal, feel free." One button and one summary
  // line here; eight real choices behind the button.
  midiOptionsButton_ = new QPushButton(text(MidiSf2OptionsDialog::kTitleKey), formCard);
  midiOptionsButton_->setObjectName(QStringLiteral("exportMidiOptions"));
  midiOptionsSummary_ = new QLabel(MidiSf2OptionsDialog::summaryFor(midiSf2Options_), formCard);
  midiOptionsSummary_->setObjectName(QStringLiteral("openCardDesc"));
  midiOptionsRow_ = new QHBoxLayout();
  midiOptionsRow_->setContentsMargins(0, 0, 0, 0);
  midiOptionsRow_->setSpacing(10);
  midiOptionsRow_->addWidget(midiOptionsButton_);
  midiOptionsRow_->addWidget(midiOptionsSummary_, 1);
  form_->addRow(QString(), midiOptionsRow_);

  // THE CHANNEL-LIMIT SENTENCE, shown only while the MID/SF2 tab is open and the chosen options really wrap the
  // song's parts past MIDI's fifteen melodic channels. It lives with the form rather than inside the tab body
  // because the tab is a bare placeholder in this dialog (the options popup owns the controls), so a caption
  // here is the only place a whole sentence fits without a scroll area. `theme_.caution` is the project's warning
  // colour: no literal colour belongs in a dialog.
  midiWrapWarning_ = new QLabel(formCard);
  midiWrapWarning_->setObjectName(QStringLiteral("exportMidiWrapWarning"));
  midiWrapWarning_->setWordWrap(true);
  midiWrapWarning_->setStyleSheet(
      QStringLiteral("color: %1; font-size: " AKSEQ_QSS_PX_11 "; margin-top: 4px;").arg(theme_.caution.name()));
  midiWrapWarning_->setVisible(false);
  form_->addRow(QString(), midiWrapWarning_);
  connect(midiOptionsButton_, &QPushButton::clicked, this, [this]() {
    MidiSf2OptionsDialog optionsDialog(theme_, midiSf2Options_, this);
    if (optionsDialog.exec() != QDialog::Accepted) return;
    midiSf2Options_ = optionsDialog.options();
    if (midiOptionsSummary_ != nullptr) {
      midiOptionsSummary_->setText(MidiSf2OptionsDialog::summaryFor(midiSf2Options_));
    }
    refreshMidiWrapWarning();
  });

  // THE FORM ITSELF MUST REACH THE CARD. This line sat after the removed driver-base label; without it the
  // layout has no rows at all, which the screenshot check caught as a modal with only the fade row visible.
  formCardLayout->addLayout(form_);
  formCardLayout->addStretch(1);
  column->addWidget(formCard, 1);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  auto* okBtn = buttons->button(QDialogButtonBox::Ok);
  okButton_ = okBtn;
  okBtn->setText(text("dialog.ok"));
  okBtn->setObjectName(QStringLiteral("primaryButton"));
  okBtn->setDefault(true);
  buttons->button(QDialogButtonBox::Cancel)->setText(text("dialog.cancel"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);

  connect(tabs_, &QTabWidget::currentChanged, this, [this](int) {
    syncFormatLabels();
    syncTabRows();
  });
  syncTabRows();

  // Compute one fixed width, header height, card height, and dialog height across all tabs so
  // switching formats never resizes the modal or shifts the tab bar / OK-Cancel strip by even 1 px.
  ensurePolished();
  headerFrame->ensurePolished();
  note_->ensurePolished();
  tabs_->ensurePolished();
  formCard->ensurePolished();
  buttons->ensurePolished();
  int fixedW = 560;
  int maxNoteH = 0;
  int maxHeaderH = 0;
  int maxFormH = 0;
  {
    const QSignalBlocker blocker(tabs_);
    for (int i = 0; i < tabs_->count(); ++i) {
      tabs_->setCurrentIndex(i);
      syncFormatLabels();
      syncTabRows();
      form_->invalidate();
      formCardLayout->invalidate();
      column->invalidate();
      column->activate();
      fixedW = std::max(fixedW, sizeHint().width());
    }
    const QMargins dlgMargins = column->contentsMargins();
    const QMargins hdrMargins = headerLayout->contentsMargins();
    const int noteWidth =
        std::max(200, fixedW - dlgMargins.left() - dlgMargins.right() - hdrMargins.left() -
                          hdrMargins.right());
    for (int i = 0; i < tabs_->count(); ++i) {
      tabs_->setCurrentIndex(i);
      syncFormatLabels();
      const int h = note_->hasHeightForWidth() ? note_->heightForWidth(noteWidth)
                                               : note_->sizeHint().height();
      maxNoteH = std::max(maxNoteH, h);
    }
    note_->setFixedHeight(maxNoteH);
    for (int i = 0; i < tabs_->count(); ++i) {
      tabs_->setCurrentIndex(i);
      syncFormatLabels();
      headerLayout->invalidate();
      headerLayout->activate();
      maxHeaderH = std::max(maxHeaderH, headerFrame->sizeHint().height());
    }
    headerFrame->setFixedHeight(maxHeaderH);
    tabs_->setFixedHeight(tabs_->sizeHint().height());
    buttons->setFixedHeight(buttons->sizeHint().height());
    for (int i = 0; i < tabs_->count(); ++i) {
      tabs_->setCurrentIndex(i);
      syncFormatLabels();
      syncTabRows();
      form_->invalidate();
      formCardLayout->invalidate();
      form_->activate();
      formCardLayout->activate();
      const int cardH = std::max({formCard->sizeHint().height(),
                                  formCardLayout->sizeHint().height(),
                                  formCardLayout->minimumSize().height()});
      maxFormH = std::max(maxFormH, cardH);
    }
    formCard->setFixedHeight(maxFormH);
    tabs_->setCurrentIndex(0);
    syncFormatLabels();
    syncTabRows();
    column->invalidate();
    column->activate();
    const int fixedH =
        dlgMargins.top() + dlgMargins.bottom() + maxHeaderH + tabs_->height() + maxFormH +
        buttons->height() + (column->spacing() * 3);
    setFixedSize(fixedW, fixedH);
  }
}

void ExportDialog::syncTabRows() {
  if (form_ == nullptr) return;
  const ExportFormat active = format();
  const bool native = active == ExportFormat::Psf;
  const bool midi = active == ExportFormat::MidiSf2;
  const bool wav = active == ExportFormat::Wav;
  const bool spc = selectedDriverIsSnes();
  const bool module = driverWritesModule(outputDriverId_);
  const bool vgm = driverWritesVgm(outputDriverId_);
  const bool psf2 = driverWritesPsf2(outputDriverId_);
  const bool n64 = driverWritesN64Sequence(outputDriverId_);
  const bool psf1 = native && !spc && !module && !vgm && !psf2 && !n64;
  const bool unlocked = isDriverUnlocked();

  form_->setRowVisible(title_, psf1 || (native && spc));
  form_->setRowVisible(artist_, psf1);
  form_->setRowVisible(comment_, psf1);
  form_->setRowVisible(system_, native);
  form_->setRowVisible(selfContainedCheck_,
                       psf1 && driverSupportsSelfContainedToggle(outputDriverId_));
  form_->setRowVisible(lockWarning_, native && !unlocked);
  form_->setRowVisible(length_, psf1 || wav);
  form_->setRowVisible(fade_, psf1 || wav);
  if (fade_ != nullptr) fade_->setEnabled(psf1 || wav);
  form_->setRowVisible(includeSf2_, midi);
  form_->setRowVisible(midiOptionsRow_, midi);

  if (okButton_ != nullptr) {
    okButton_->setEnabled(!native || unlocked);
  }
  refreshMidiWrapWarning();
}

void ExportDialog::refreshMidiWrapWarning() {
  if (midiWrapWarning_ == nullptr) return;
  bool show = false;
  if (hubScore_ != nullptr && format() == ExportFormat::MidiSf2) {
    const akseq::exporter::MidiChannelWrapSummary wrap =
        akseq::exporter::summarizeMidiChannelWrap(*hubScore_, midiSf2Options_);
    if (wrap.wrapped) {
      midiWrapWarning_->setText(
          text("export.midi.wrapWarning", {{"parts", std::to_string(wrap.totalMelodicParts)},
                                           {"channels", std::to_string(wrap.availableChannels)}}));
      show = true;
    }
  }
  if (form_ != nullptr) {
    form_->setRowVisible(midiWrapWarning_, show);
  } else {
    midiWrapWarning_->setVisible(show);
  }
}

QString ExportDialog::outputDriverId() const { return outputDriverId_; }

bool ExportDialog::hasOutputDriverControlForCheck() const { return false; }

bool ExportDialog::selectedDriverIsSnes() const { return driverWritesSpc(outputDriverId()); }

void ExportDialog::syncFormatLabels() {
  // ONE DERIVATION, TWO SURFACES. The tab title is the user's own words ("show 'SPC' instead of 'PSF'"),
  // and the header sentence would otherwise still promise that "PSF patches the edited song back into its
  // original container and needs a source file" while a `.spc` snapshot is what is about to be written.
  const bool spc = selectedDriverIsSnes();
  // AND THE IT WRITER SAYS "IT MODULE": a complete module file is not a PSF either (docs/138).
  const bool module = driverWritesModule(outputDriverId());
  const bool vgm = driverWritesVgm(outputDriverId());
  const bool psf2 = driverWritesPsf2(outputDriverId());
  const bool n64Sequence = driverWritesN64Sequence(outputDriverId());
  // The native tab is looked up by format data, not by index: a read-only driver has no native tab
  // (tab 0 is then MID/SF2), and the other tabs must never be renamed in its place.
  if (tabs_ != nullptr) {
    for (int i = 0; i < tabs_->count(); ++i) {
      if (tabs_->tabBar()->tabData(i).toInt() != static_cast<int>(ExportFormat::Psf)) continue;
      tabs_->setTabText(i, text(module ? "export.tab.it"
                                      : vgm ? "export.tab.vgm"
                                      : spc ? "export.tab.spc"
                                            : psf2 ? "export.tab.psf2"
                                                   : n64Sequence ? "export.tab.n64"
                                                                 : "export.tab.psf"));
      break;
    }
  }
  if (note_ != nullptr) {
    // THE HEADER DESCRIBES THE TAB THAT IS OPEN, not always the first one. The sentence was set once at
    // construction, so the MID/SF2 tab explained what PSF does (and the WAV tab what SPC does) - a modal
    // contradicting its own selected tab.
    if (format() == ExportFormat::MidiSf2) {
      note_->setText(text("export.note.mid"));
    } else if (format() == ExportFormat::Wav) {
      note_->setText(text("export.note.wav"));
    } else {
      note_->setText(text(module ? "export.note.it"
                                 : vgm ? "export.note.vgm"
                                 : spc ? "export.note.spc"
                                       : psf2 ? "export.note.psf2"
                                              : n64Sequence ? "export.note.n64" : "export.note"));
    }
  }
  // THE MUSIC-SYSTEM ROW NAMES THE DRIVER THAT WILL WRITE, not the loaded document's source. The user's
  // 2026-10-19 report: with an FF7 song converted under the FF4 driver the modal said "Music system: FF7"
  // while the file about to be written was an FF4-driver `.spc`. The row is derived from the writer this
  // dialog will dispatch to, never from a second copy of the session id.
  if (system_ != nullptr) {
    if (const akseq::config::MusicSystemDriver* row =
            akseq::config::driverById(outputDriverId_.toStdString());
        row != nullptr) {
      system_->setText(QString::fromStdString(akseq::loc::tr(row->title)));
    }
  }

  const bool unlocked = isDriverUnlocked();
  // The lock warning is about the native writer's driver base. MID/SF2 and WAV do not use it, and a
  // read-only driver has no native tab at all, so the warning only belongs on the native PSF/SPC/IT tab.
  const bool nativeLocked = format() == ExportFormat::Psf && !unlocked;
  if (lockWarning_ != nullptr) {
    if (nativeLocked) {
      const std::string req = akseq::driver::driverRequirementDescription(outputDriverId_.toStdString());
      lockWarning_->setText(QString::fromStdString(req));
    }
    if (form_ != nullptr) {
      form_->setRowVisible(lockWarning_, nativeLocked);
    } else {
      lockWarning_->setVisible(nativeLocked);
    }
  }
  if (okButton_ != nullptr && format() == ExportFormat::Psf) {
    okButton_->setEnabled(unlocked);
  }
}

bool ExportDialog::isDriverUnlocked() const {
  return akseq::driver::isDriverUnlocked(outputDriverId_.toStdString());
}

bool ExportDialog::exportSelfContained() const {
  return selfContainedCheck_ != nullptr && selfContainedCheck_->isChecked();
}

bool ExportDialog::exportAllowedForCheck() const {
  return true;
}

QString ExportDialog::formatTabText() const {
  if (tabs_ == nullptr) return QString();
  for (int i = 0; i < tabs_->count(); ++i) {
    if (tabs_->tabBar()->tabData(i).toInt() == static_cast<int>(ExportFormat::Psf)) return tabs_->tabText(i);
  }
  return QString();
}

QString ExportDialog::systemTextForCheck() const {
  return system_ == nullptr ? QString() : system_->text();
}

ExportFormat ExportDialog::format() const {
  if (tabs_ != nullptr && tabs_->currentIndex() >= 0) {
    const int tabFormat = tabs_->tabBar()->tabData(tabs_->currentIndex()).toInt();
    if (tabFormat == static_cast<int>(ExportFormat::MidiSf2)) return ExportFormat::MidiSf2;
    if (tabFormat == static_cast<int>(ExportFormat::Wav)) return ExportFormat::Wav;
    if (tabFormat == static_cast<int>(ExportFormat::Psf)) return ExportFormat::Psf;
  }
  return ExportFormat::Psf;
}

QString ExportDialog::title() const { return title_ == nullptr ? QString() : title_->text(); }
QString ExportDialog::artist() const { return artist_ == nullptr ? QString() : artist_->text(); }
QString ExportDialog::comment() const { return comment_ == nullptr ? QString() : comment_->text(); }
bool ExportDialog::includeSf2() const { return includeSf2_ != nullptr && includeSf2_->isChecked(); }
double ExportDialog::lengthSeconds() const {
  return length_ == nullptr ? 0.0 : static_cast<double>(length_->value());
}
double ExportDialog::fadeSeconds() const {
  return fade_ == nullptr ? 0.0 : static_cast<double>(fade_->value());
}

void ExportDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

QString ExportDialog::summary() const {
  const char* which = "psf";
  if (format() == ExportFormat::MidiSf2) which = "mid/sf2";
  if (format() == ExportFormat::Wav) which = "wav";
  // THE FORMAT TOKEN FOLLOWS THE WRITER, like the tab title: the SNES writers produce a `.spc` snapshot.
  if (format() == ExportFormat::Psf && selectedDriverIsSnes()) which = "spc";
  if (format() == ExportFormat::Psf && driverWritesPsf2(outputDriverId())) which = "psf2";
  if (format() == ExportFormat::Psf && driverWritesN64Sequence(outputDriverId())) which = "n64";
  if (format() == ExportFormat::Psf && driverWritesVgm(outputDriverId())) which = "vgm";
  return QStringLiteral("export %1  \"%2\"  artist \"%3\"  length %4s  fade %5s  sf2=%6")
      .arg(QString::fromLatin1(which))
      .arg(title())
      .arg(artist())
      .arg(static_cast<int>(lengthSeconds()))
      .arg(static_cast<int>(fadeSeconds()))
      .arg(includeSf2() ? 1 : 0);
}

}  // namespace akseq::ui
