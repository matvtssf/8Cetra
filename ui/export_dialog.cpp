#include "export_dialog.h"

#include "akseq/config/driver.h"
#include "akseq/codec/snes/snes_export_base.h"  // the reference snapshot the app supplies itself
#include "akseq/driver/registry.h"
#include "akseq/loc/loc.h"
#include "aram_pane.h"
#include "dialog_chrome.h"
#include "io_dialogs.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QSpinBox>
#include <QComboBox>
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
// to show 'SPC' instead of 'PSF' when exporting in FF4 5 or 6 drivers"). The FF4/FF5/FF6 output drivers
// return a complete SPC700 snapshot (`OutputForm::SpcSnapshot`), not a PSF container, so the modal must
// call the format SPC. The predicate is the registry's own family test, not a list of ids, so the next
// SNES writer is labelled correctly without a second edit here.
bool driverWritesSpc(const QString& driverId) {
  if (driverId.isEmpty()) return false;
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(driverId.toStdString());
  return driver != nullptr &&
         akseq::config::akaoVersionFamily(driver->version()) == akseq::config::AkaoVersionFamily::Snes;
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
  if (channelBudget > 0 && channelBudget < 24 && trackCount > channelBudget) return true;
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

  // THE CHANNEL SENTENCE IS THE RED ONE: it is a hard architectural limit, not a number that could fit with a
  // different arrangement. The Theme's `danger` is the same red the VU strip paints channels 9-24 with.
  auto* channelNote = new QLabel(
      text(kChannelsKey, {{"budget", std::to_string(channelBudget)},
                          {"tracks", std::to_string(trackCount)}}),
      card);
  channelNote->setWordWrap(true);
  channelNote->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;").arg(theme_.danger.name()));
  cardLayout->addWidget(channelNote);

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

ExportDialog::ExportDialog(const Theme& theme, const QString& songTitle, const QString& songSystem,
                           double lengthSeconds, const QString& outputDriverId, QWidget* parent)
    : QDialog(parent), theme_(theme) {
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
  note_->setObjectName(QStringLiteral("openCardDesc"));
  headerLayout->addWidget(note_);

  column->addWidget(headerFrame);

  // ---- THE FORMAT TABS ----
  tabs_ = new QTabWidget(this);
  tabs_->addTab(new QWidget(this), text("export.tab.psf"));
  tabs_->addTab(new QWidget(this), text("export.tab.mid"));
  tabs_->addTab(new QWidget(this), text("export.tab.wav"));
  column->addWidget(tabs_);

  // ---- METADATA & SETTINGS CARD ----
  auto* formCard = new QFrame(this);
  formCard->setObjectName(QStringLiteral("dialogCard"));
  auto* formCardLayout = new QVBoxLayout(formCard);
  formCardLayout->setContentsMargins(16, 14, 16, 14);
  formCardLayout->setSpacing(8);

  auto* form = new QFormLayout();
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
  form->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
  form->setSpacing(8);

  title_ = new QLineEdit(songTitle, formCard);
  title_->setObjectName(QStringLiteral("exportTitle"));
  form->addRow(text("export.meta.title"), title_);

  artist_ = new QLineEdit(formCard);
  artist_->setObjectName(QStringLiteral("exportArtist"));
  artist_->setPlaceholderText(text("export.meta.artistPlaceholder"));
  form->addRow(text("export.meta.artist"), artist_);

  comment_ = new QLineEdit(formCard);
  comment_->setObjectName(QStringLiteral("exportComment"));
  form->addRow(text("export.meta.comment"), comment_);

  system_ = new QLabel(songSystem, formCard);
  system_->setObjectName(QStringLiteral("openCardBadge"));
  form->addRow(text("export.meta.system"), system_);

  // WHICH ENCODER WRITES THE PSF. Built from the plugin registry (docs/83 §2), not from the config
  // catalogue: a driver is offered here exactly when this build can encode with it. Hidden on the other
  // two tabs, where a PSF container is not being written at all.
  outputDriver_ = new QComboBox(formCard);
  outputDriver_->setObjectName(QStringLiteral("exportOutputDriver"));
  for (const akseq::driver::OutputDriver* driver : akseq::driver::outputDrivers()) {
    const akseq::config::MusicSystemDriver* system = akseq::config::driverById(driver->id());
    const QString label = system != nullptr
                              ? QString::fromStdString(akseq::loc::tr(system->title))
                              : QString::fromStdString(std::string(driver->id()));
    outputDriver_->addItem(label);
    outputDriver_->setItemData(outputDriver_->count() - 1,
                               QString::fromLatin1(driver->id().data(),
                                                   static_cast<int>(driver->id().size())),
                               Qt::UserRole);
  }
  if (const int wanted = outputDriver_->findData(outputDriverId); wanted >= 0) {
    outputDriver_->setCurrentIndex(wanted);
  }
  form->addRow(text("export.meta.outputDriver"), outputDriver_);

  // ---- THE SPC DRIVER BASE, CHOSEN HERE SO PRESSING EXPORT NEVER OPENS AN OPEN PICKER ----
  //
  // The user, 2026-10-18: "your exports for SPCs are open dialogue boxes, not save as dialogue boxes."
  // The FF4/FF5/FF6 writers follow the user's own unedited `.spc`, and asking for it after the Export modal
  // closed put an OPEN picker in the export sequence. So it lives in this row: a readable path plus Browse,
  // seeded by the shell from the loaded snapshot or a remembered base. `refreshDriverBaseRow` gates OK on it
  // for a SNES writer, which is what guarantees the only file dialog AFTER Export is the Save As one.
  driverBaseRow_ = new QWidget(formCard);
  auto* driverBaseLayout = new QHBoxLayout(driverBaseRow_);
  driverBaseLayout->setContentsMargins(0, 0, 0, 0);
  driverBaseLayout->setSpacing(8);
  driverBaseEdit_ = new QLineEdit(driverBaseRow_);
  driverBaseEdit_->setObjectName(QStringLiteral("exportDriverBase"));
  driverBaseEdit_->setReadOnly(true);
  driverBaseLayout->addWidget(driverBaseEdit_, 1);
  auto* driverBaseBrowse = new QPushButton(text("export.driverBase.browse"), driverBaseRow_);
  driverBaseBrowse->setObjectName(QStringLiteral("exportDriverBaseBrowse"));
  driverBaseLayout->addWidget(driverBaseBrowse);
  driverBaseLabel_ = new QLabel(text("export.meta.driverBase"), formCard);
  form->addRow(driverBaseLabel_, driverBaseRow_);
  connect(driverBaseBrowse, &QPushButton::clicked, this, [this]() {
    // BROWSE IS THE ONLY OPEN PICKER, and it is the user's own click inside the modal - not something the
    // export does to them after they pressed Export. A cancelled picker leaves the row as it was.
    const QString chosen = akseq::ui::chooseSpcDriverBasePath(this, driverBaseStartDir_);
    if (chosen.isEmpty()) return;
    driverBasePath_ = chosen;
    refreshDriverBaseRow();
  });

  // THE FORMAT TAB FOLLOWS THE WRITER. Retitled HERE because the combo that decides it is created here:
  // the dialog is seeded from the driver it was constructed with, and a change of writer re-labels the tab
  // and the header sentence at once (the user's report, quoted on `driverWritesSpc`).
  connect(outputDriver_, &QComboBox::currentIndexChanged, this, [this](int) { syncFormatLabels(); });
  syncFormatLabels();

  length_ = makeSeconds(formCard, lengthSeconds, 3600);
  form->addRow(text("export.length"), length_);
  fade_ = makeSeconds(formCard, defaultFadeFor(lengthSeconds), 600);
  form->addRow(text("export.fadeout"), fade_);

  includeSf2_ = new QCheckBox(text("export.includeSf2"), formCard);
  includeSf2_->setChecked(true);
  form->addRow(QString(), includeSf2_);

  formCardLayout->addLayout(form);

  // WHAT IS MISSING, SAID WHERE THE CHOICE IS. A disabled OK with no explanation would be a dead end; this
  // sentence is only shown while an SPC writer has no usable driver base (the user's report called the base
  // request an "open dialogue box", so its requirement is stated in the modal instead of after Export).
  driverBaseRequired_ = new QLabel(text("export.driverBase.required"), formCard);
  driverBaseRequired_->setWordWrap(true);
  driverBaseRequired_->setObjectName(QStringLiteral("exportDriverBaseRequired"));
  driverBaseRequired_->setStyleSheet(
      QStringLiteral("color: %1; font-weight: 600;").arg(theme_.danger.name()));
  formCardLayout->addWidget(driverBaseRequired_);

  column->addWidget(formCard);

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

  // The SF2 sibling only exists for the MID/SF2 tab — it is the samples half of that pair and means nothing on
  // the other two. Hidden rather than greyed, so the dialog does not offer a control that does nothing.
  const auto syncSf2 = [this]() {
    const bool midi = format() == ExportFormat::MidiSf2;
    includeSf2_->setVisible(midi);
    // The output driver is a PSF concept; showing it on the MIDI/WAV tabs would offer a choice that
    // changes nothing. Hidden rather than disabled, like the SF2 checkbox beside it.
    if (outputDriver_ != nullptr) outputDriver_->setVisible(format() == ExportFormat::Psf);
    // Fadeout applies to rendered audio only: a PSF is a container and a MIDI is notes, so neither has a tail to
    // fade. Disabled rather than hidden, because the value is still worth SEEING — it is what a WAV would use.
    fade_->setEnabled(format() == ExportFormat::Wav);
    // The driver base is a PSF-tab concept too: hidden with the driver combo, and the OK gate lifted with it.
    refreshDriverBaseRow();
  };
  connect(tabs_, &QTabWidget::currentChanged, this, [syncSf2](int) { syncSf2(); });
  syncSf2();
}

QString ExportDialog::outputDriverId() const {
  const QVariant current = outputDriver_ == nullptr ? QVariant() : outputDriver_->currentData(Qt::UserRole);
  return current.toString();
}

bool ExportDialog::selectedDriverIsSnes() const { return driverWritesSpc(outputDriverId()); }

void ExportDialog::syncFormatLabels() {
  // ONE DERIVATION, TWO SURFACES. The tab title is the user's own words ("show 'SPC' instead of 'PSF'"),
  // and the header sentence would otherwise still promise that "PSF patches the edited song back into its
  // original container and needs a source file" while a `.spc` snapshot is what is about to be written.
  const bool spc = selectedDriverIsSnes();
  if (tabs_ != nullptr && tabs_->count() > 0) {
    tabs_->setTabText(0, text(spc ? "export.tab.spc" : "export.tab.psf"));
  }
  if (note_ != nullptr) note_->setText(text(spc ? "export.note.spc" : "export.note"));
  // The driver-base row belongs to the same decision: which writer, and therefore whether a base is needed.
  refreshDriverBaseRow();
}

bool ExportDialog::hasUsableDriverBase() const {
  if (!driverBasePath_.isEmpty()) {
    // A path that no longer exists is not usable: the writer would fail after the Save As picker, and the
    // guarantee this row exists for is that Export never leads to an OPEN dialog to repair it.
    return QFileInfo::exists(driverBasePath_);
  }
  // The loaded document's own `.spc` is the unedited snapshot the writer needs, so when its game is the
  // selected target the user has already provided the base and must not be asked for it again.
  if (!snapshotDriverId_.isEmpty() && outputDriverId() == snapshotDriverId_) return true;
  // AND 8CETRA SUPPLIES ONE for every FF4/FF5/FF6 writer (the user: "why aren't we supplying it for them?"),
  // so this is normally the answer and the user is asked for nothing.
  return !akseq::codec::snes::suppliedSnesExportBase(outputDriverId().toStdString()).empty();
}

void ExportDialog::refreshDriverBaseRow() {
  if (driverBaseLabel_ == nullptr || driverBaseRow_ == nullptr) return;
  const bool show = format() == ExportFormat::Psf && selectedDriverIsSnes();
  driverBaseLabel_->setVisible(show);
  driverBaseRow_->setVisible(show);
  if (driverBaseEdit_ != nullptr) {
    const QString driverId = outputDriverId();
    const bool snapshotSupplies = !snapshotDriverId_.isEmpty() && driverId == snapshotDriverId_;
    const bool supplied = !akseq::codec::snes::suppliedSnesExportBase(driverId.toStdString()).empty();
    // PRECEDENCE IN THE ROW MATCHES THE WRITER: an explicit path (Browse, a remembered/`--driver-base` base or
    // the loaded song's own file) wins, then the loaded snapshot, then the application's supplied image.
    const QString shown = !driverBasePath_.isEmpty()
                              ? driverBasePath_
                              : (snapshotSupplies ? snapshotLabel_
                                                  : (supplied ? text("export.driverBase.supplied")
                                                              : QString()));
    driverBaseEdit_->setText(shown);
    driverBaseEdit_->setCursorPosition(0);  // show the start of the path, not its tail
    driverBaseEdit_->setToolTip(shown);
  }
  // THE GATE is now the pathological case: the application supplies a base for every SPC writer, so a SNES
  // export is blocked only when no base exists at all (a build whose generated SNES data is missing). Keep
  // the red sentence for that case rather than silently letting Export open an OPEN picker afterwards.
  const bool blocked = show && !hasUsableDriverBase();
  if (driverBaseRequired_ != nullptr) driverBaseRequired_->setVisible(blocked);
  if (okButton_ != nullptr) okButton_->setEnabled(!blocked);
}

void ExportDialog::setDriverBaseSeed(const QString& snapshotDriverId, const QString& snapshotLabel,
                                     const QString& chosenPath, const QString& startDir) {
  snapshotDriverId_ = snapshotDriverId;
  snapshotLabel_ = snapshotLabel;
  driverBasePath_ = chosenPath;
  driverBaseStartDir_ = startDir;
  refreshDriverBaseRow();
}

bool ExportDialog::exportAllowedForCheck() const {
  return okButton_ == nullptr || okButton_->isEnabled();
}

QString ExportDialog::formatTabText() const {
  return tabs_ == nullptr || tabs_->count() == 0 ? QString() : tabs_->tabText(0);
}

QString ExportDialog::selectOutputDriverForCheck(const QString& driverId) {
  // THE REAL CONTROL, not a re-implementation: `setCurrentIndex` emits the same `currentIndexChanged` a
  // user's selection emits, so this exercises the connection that keeps the tab title in step.
  if (outputDriver_ != nullptr) {
    const int wanted = outputDriver_->findData(driverId);
    if (wanted >= 0 && wanted != outputDriver_->currentIndex()) outputDriver_->setCurrentIndex(wanted);
  }
  return formatTabText();
}

ExportFormat ExportDialog::format() const {
  switch (tabs_ == nullptr ? 0 : tabs_->currentIndex()) {
    case 1:
      return ExportFormat::MidiSf2;
    case 2:
      return ExportFormat::Wav;
    default:
      return ExportFormat::Psf;
  }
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
  return QStringLiteral("export %1  \"%2\"  artist \"%3\"  length %4s  fade %5s  sf2=%6")
      .arg(QString::fromLatin1(which))
      .arg(title())
      .arg(artist())
      .arg(static_cast<int>(lengthSeconds()))
      .arg(static_cast<int>(fadeSeconds()))
      .arg(includeSf2() ? 1 : 0);
}

}  // namespace akseq::ui
