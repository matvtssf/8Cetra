#include "instrument_destinations_dialog.h"
#include "dialog_chrome.h"
#include "driver_picker.h"  // driverPickerLabel: "<system> - <game>", the one label every picker composes

#include "akseq/config/driver.h"                   // the driver registry: the TARGET picker and the titles
#include "akseq/driver/registry.h"                 // outputTargetForSource: the REAL conversion destination
#include "akseq/loc/loc.h"                         // every word in this dialog comes from the catalogue

#include <QAbstractItemView>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <QVariant>
#include <QWindow>

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>

namespace akseq::ui {
namespace {

// THE TABLE'S HEIGHT IS ITS CONTENT'S, not the layout's. The section this dialog owns used to sit in the
// pane's scrolling stack; as the only content of a dialog it must show all eight effects at once, because
// a row hidden behind an inner scroll bar is information the dialog was opened to show. These are the same
// numbers the pane's report table used; the header is 30 because the dialog stylesheet's header padding is
// larger than the pane's, and 30px lets the header text sit without clipping.
constexpr int kTableHeaderHeight = 30;
constexpr int kTableRowHeight = 30;

[[nodiscard]] QString locText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

[[nodiscard]] QString locText(const char* key,
                              std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

// A DRIVER ID IS BYTES, NOT TEXT: it is persisted in the settings file and compared, never translated.
// It is decoded as UTF-8 only to travel through Qt's string type (the same conversion the pane used).
[[nodiscard]] QString fromId(std::string_view id) {
  return QString::fromUtf8(id.data(), static_cast<int>(id.size()));
}

}  // namespace

InstrumentDestinationsDialog::InstrumentDestinationsDialog(const Theme& theme,
                                                           const std::string& outputDriverId,
                                                           akseq::config::InstrumentKind kind,
                                                           QWidget* parent)
    : QDialog(parent), theme_(theme), outputDriverId_(outputDriverId), kind_(kind) {
  setWindowTitle(locText("instrument.dest.heading"));
  // FRAMELESS, LIKE THE OTHER MODALS: the shell draws no caption, so the dialog carries its own title row
  // and the press-and-drag strip below (mousePressEvent) keeps it movable.
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(620);
  setStyleSheet(theme_.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);

  // THE HEADER ROW: the dialog's title and the one close glyph, the same shape DriverChangeDialog uses.
  auto* headerRow = new QHBoxLayout();
  headerRow->setContentsMargins(0, 0, 0, 0);
  auto* title = new QLabel(locText("instrument.dest.heading"), this);
  title->setObjectName(QStringLiteral("dialogHeaderTitle"));
  headerRow->addWidget(title);
  headerRow->addStretch(1);
  headerRow->addWidget(makeModalCloseButton(this));
  column->addLayout(headerRow);

  // THE OUTPUT DRIVER LINE is the driver this SESSION plays, resolved from the id the constructor was
  // handed. An id the registry does not know is a real state — an old settings file naming a removed
  // driver — and reads as the catalog's "(unknown driver)"; the pane's line said the same.
  const akseq::config::MusicSystemDriver* running = akseq::config::driverById(outputDriverId_);
  auto* driverRow = new QHBoxLayout();
  driverRow->setContentsMargins(0, 0, 0, 0);
  driverRow->setSpacing(metrics::kPadSmall);
  auto* driverLabel = new QLabel(locText("instrument.dest.driver"), this);
  driverLabel->setObjectName(QStringLiteral("formLabel"));
  outputDriverValue_ = new QLabel(
      running != nullptr ? QString::fromStdString(akseq::loc::tr(running->title))
                         : QString::fromStdString(akseq::loc::tr("driver.unknown")),
      this);
  outputDriverValue_->setObjectName(QStringLiteral("outputDriverValue"));
  driverRow->addWidget(driverLabel);
  driverRow->addWidget(outputDriverValue_);
  driverRow->addStretch(1);
  column->addLayout(driverRow);

  // THE TARGET DRIVER PICKER lists EVERY registered driver with its catalogue title as the text and its
  // stable id as item data, so the selection can be mapped back to a profile however the title is
  // translated at the moment. Unlike the New Song dialog, a non-`Current` driver is a legitimate answer
  // here: the question is "where WOULD this driver store the effects", which is what a comparison is for.
  //
  // THE LABEL AND THE ORDER ARE SHARED (the user, 2026-11-08): `driverPickerLabel` puts the system before
  // the game ("SFC/SNES - FINAL FANTASY IV") and `config::drivers()` is release order, so this picker reads
  // the same sequence as the other four.
  auto* targetRow = new QHBoxLayout();
  targetRow->setContentsMargins(0, 0, 0, 0);
  targetRow->setSpacing(metrics::kPadSmall);
  auto* targetLabel = new QLabel(locText("instrument.dest.target"), this);
  targetLabel->setObjectName(QStringLiteral("formLabel"));
  target_ = new QComboBox(this);
  target_->setObjectName(QStringLiteral("targetDriverCombo"));
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    target_->addItem(driverPickerLabel(driver), fromId(driver.id));
  }
  // THE DIALOG OPENS ON THE OUTPUT DRIVER, so it first describes the driver the session actually plays;
  // an id the registry does not know falls back to the default driver, the same reference the profile
  // fallback in `targetProfile()` uses. The default id is compile-time checked to be in the registry, so
  // the fallback always lands on a row.
  const std::string initialTarget = akseq::config::driverById(outputDriverId_) != nullptr
                                        ? outputDriverId_
                                        : std::string(akseq::config::defaultDriver().id);
  for (int index = 0; index < target_->count(); ++index) {
    if (target_->itemData(index).toString().toStdString() == initialTarget) {
      target_->setCurrentIndex(index);
      break;
    }
  }
  targetRow->addWidget(targetLabel);
  targetRow->addWidget(target_);
  targetRow->addStretch(1);
  column->addLayout(targetRow);

  // THE EIGHT-ROW REPORT. Read-only is set on the CELLS as well as the view: NoEditTriggers stops the
  // typing, but each item would still claim to be editable, and this dialog is information, not an editor.
  table_ = new QTableWidget(this);
  table_->setObjectName(QStringLiteral("effectDestTable"));
  table_->setColumnCount(3);
  table_->setRowCount(akseq::config::kInstrumentEffectCount);
  table_->setHorizontalHeaderLabels(
      {locText("instrument.dest.column.effect"), locText("instrument.dest.column.storage"),
       locText("instrument.dest.column.carrier")});
  table_->setAlternatingRowColors(false);
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->setSelectionMode(QAbstractItemView::SingleSelection);
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->verticalHeader()->setVisible(false);
  table_->verticalHeader()->setDefaultSectionSize(kTableRowHeight);
  table_->horizontalHeader()->setFixedHeight(kTableHeaderHeight);
  table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
  table_->horizontalHeader()->setStretchLastSection(false);
  table_->horizontalHeader()->setHighlightSections(false);
  table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  table_->setFixedHeight(kTableHeaderHeight +
                         kTableRowHeight * akseq::config::kInstrumentEffectCount + 4);
  column->addWidget(table_);

  capabilities_ = new QLabel(this);
  capabilities_->setObjectName(QStringLiteral("dialogNote"));
  capabilities_->setWordWrap(true);
  column->addWidget(capabilities_);

  // THE APPLICATION SENTENCE says what THIS build would do with the values for the selected target; the
  // word behind it is one of three, and the sentence is resolved from the same word the summary prints.
  application_ = new QLabel(this);
  application_->setObjectName(QStringLiteral("applicationLine"));
  application_->setWordWrap(true);
  column->addWidget(application_);

  auto* buttons = new QDialogButtonBox(this);
  auto* closeBtn = buttons->addButton(locText("dialog.close"), QDialogButtonBox::AcceptRole);
  closeBtn->setObjectName(QStringLiteral("primaryButton"));
  closeBtn->setDefault(true);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);

  // CONNECTED AFTER THE ITEMS EXIST AND THE INITIAL SELECTION IS SET: addItem() moves the current index
  // while the first row lands, and a handler running during construction would read half-built widgets
  // (the same ordering the pane's picker used).
  connect(target_, &QComboBox::currentIndexChanged, this, [this](int) {
    rebuildDestTable();
    updateApplicationLine();
  });
  rebuildDestTable();
  updateApplicationLine();
}

QString InstrumentDestinationsDialog::targetDriverId() const {
  if (target_ != nullptr) {
    const QVariant selected = target_->currentData();
    if (selected.isValid()) return selected.toString();
  }
  return fromId(akseq::config::defaultDriver().id);
}

const akseq::config::DriverInstrumentProfile& InstrumentDestinationsDialog::targetProfile() const {
  const std::string targetId = targetDriverId().toStdString();
  if (const akseq::config::DriverInstrumentProfile* profile =
          akseq::config::instrumentProfileForDriver(targetId)) {
    return *profile;
  }
  // AN UNKNOWN ID FALLS BACK TO THE DEFAULT PROFILE rather than an empty one: `targetDriverId()` already
  // falls back to the default driver's id, so this branch is only reachable if the picker were rebuilt
  // without the registry — the same defensive fallback the pane's readback carried.
  return akseq::config::defaultInstrumentProfile();
}

QString InstrumentDestinationsDialog::applicationName() const {
  // THE BUILD'S ACTUAL VERDICT, from the output-writer registry (see instrument_standard.h 2b): a
  // registered writable writer is an encoder even when it writes the driver's own opcodes rather than
  // FF7's; a read-only writer is playback-only; only a missing writer is "noEncoder". ONE derivation for
  // the sentence, the summary and the headless check, so they cannot disagree.
  return QString::fromLatin1(akseq::config::instrumentEffectApplicationWord(
      akseq::config::instrumentEffectApplication(targetDriverId().toStdString(), targetProfile(), kind_)));
}

QString InstrumentDestinationsDialog::applicationSentenceFor(const QString& application) const {
  if (application == QLatin1String("native")) {
    return locText("instrument.application.native");
  }
  // THE REMAINING SENTENCES NAME THE DRIVER, from the catalogue title the picker itself displays, so
  // the sentence and the combo row cannot call it two different things. The title is re-resolved from the
  // selected id rather than read from the combo, so this function stays usable by the readback.
  const std::string targetId = targetDriverId().toStdString();
  std::string driverTitle = akseq::loc::tr("driver.unknown");
  if (const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(targetId)) {
    driverTitle = akseq::loc::tr(driver->title);
  }
  if (application == QLatin1String("encoded")) {
    // The driver HAS its own encoder; this sentence says what it does with the values its instrument
    // data cannot hold (the old "importBake" catalogue key is kept).
    return locText("instrument.application.importBake", {{"driver", driverTitle}});
  }
  if (application == QLatin1String("playbackOnly")) {
    return locText("instrument.application.playbackOnly", {{"driver", driverTitle}});
  }
  // NO ENCODER: name the target the registry ACTUALLY converts this driver's songs to (FF7 for the 2A03
  // rows, FF9 for the PSX source-only systems, SMW for All-Stars, ...). Never the old hard-coded "FF7
  // stream": it is false for every source whose preferred target is FF9 or its own playback driver.
  if (const akseq::driver::OutputDriver* destination =
          akseq::driver::outputTargetForSource(targetId);
      destination != nullptr && destination->id() != targetId) {
    if (const akseq::config::MusicSystemDriver* destinationRow =
            akseq::config::driverById(destination->id());
        destinationRow != nullptr && !destinationRow->title.empty()) {
      return locText("instrument.application.noEncoderTarget",
                     {{"driver", driverTitle},
                      {"target", akseq::loc::tr(destinationRow->title)}});
    }
  }
  return locText("instrument.application.noEncoder", {{"driver", driverTitle}});
}

QString InstrumentDestinationsDialog::applicationWordFromLabel() const {
  if (application_ == nullptr) return QStringLiteral("none");
  const QString shown = application_->text();
  for (const char* word : {"native", "encoded", "playbackOnly", "noEncoder"}) {
    if (shown == applicationSentenceFor(QString::fromLatin1(word))) {
      return QString::fromLatin1(word);
    }
  }
  return QStringLiteral("unresolved");
}

void InstrumentDestinationsDialog::rebuildDestTable() {
  if (table_ == nullptr) return;
  const auto plan = akseq::config::planInstrumentEffects(targetProfile(), kind_);
  // THE EFFECT'S WORD FOLLOWS THE DRIVER WHOSE STORAGE THIS TABLE DESCRIBES — the selected TARGET, because
  // the row says where THAT driver keeps the effect, and a Super Famicom target keeps an ECHO where a
  // PlayStation target keeps a REVERB (the user's rule, 2026-10-19). The target is re-selected here rather
  // than only at construction because `rebuildDestTable` runs on every picker change.
  // THE HARDWARE QUESTION, NOT THE AKAO FAMILY (2026-11-12, the io-driver audit): the N-SPC and Suzuki
  // targets (actraiser/actraiser2/smw/sd2/sd3/smrpg) are not AKAO, so the family test answered None and
  // their rows said REVERB — the PS1's word — for effect storage that lives in the S-DSP's echo registers.
  // `isSdspHardwareVersion` is the shared predicate the playback path's own switch uses.
  const akseq::config::MusicSystemDriver* targetDriver =
      akseq::config::driverById(targetDriverId().toStdString());
  const bool targetSnes =
      targetDriver != nullptr &&
      akseq::config::isSdspHardwareVersion(targetDriver->akaoVersion);
  table_->setRowCount(akseq::config::kInstrumentEffectCount);
  for (int i = 0; i < akseq::config::kInstrumentEffectCount; ++i) {
    const akseq::config::InstrumentEffectPlan& row = plan[static_cast<std::size_t>(i)];
    const akseq::config::EffectMethod& method = row.method;
    QString effectWord;
    if (row.effect == akseq::config::InstrumentEffect::Reverb) {
      effectWord = locText(targetSnes ? "effect.name.snes.upper" : "effect.name.psx.upper");
    } else {
      effectWord = locText(akseq::config::instrumentEffectNameKey(row.effect));
    }
    auto* effectItem = new QTableWidgetItem(effectWord);
    auto* storageItem = new QTableWidgetItem(
        QString::fromStdString(akseq::loc::tr(akseq::config::effectStorageNameKey(method.storage))));
    // THE CARRIER IS THE FORMAT'S OWN TEXT, wrapped in the storage word's sentence: the command/field
    // inside {command} is untranslated because it is a format fact, while "baked as"/"native:" is not.
    //
    // AN UNSUPPORTED EFFECT MAY STILL HAVE SOMETHING TO SAY. FF4 has no ADSR commands: its envelopes are the
    // hardware GAIN decay plus the driver's `$DC` SOFTWARE volume programs (docs/45), so those rows carry
    // that explanation in this column instead of a bare dash - the user asked for the report to educate
    // ("it's good to educate that FF4 uses the GAIN envelope for it"). The storage word still says
    // UNSUPPORTED, because this build has no command to write; the text explains what the driver does
    // instead.
    QString carrier;
    if (method.storage == akseq::config::EffectStorage::SequenceEvent) {
      carrier = locText("instrument.dest.bakedas", {{"command", std::string(method.carrier)}});
    } else if (method.native()) {
      carrier = locText("instrument.dest.nativeas", {{"command", std::string(method.carrier)}});
    } else if (method.storage == akseq::config::EffectStorage::Unsupported &&
               !method.carrier.empty()) {
      carrier = QString::fromStdString(std::string(method.carrier));
    }
    auto* carrierItem = new QTableWidgetItem(carrier);
    // WHEN THE FORMAT COULD STORE WHAT THIS BUILD BAKES (FF7's `0xEC` kit for a drum record's attenuation
    // and pan), the tooltip names that native home; the column itself keeps saying what will happen.
    if (!method.nativeCarrier.empty() && method.nativeStorage != method.storage) {
      carrierItem->setToolTip(
          locText("instrument.dest.nativeas", {{"command", std::string(method.nativeCarrier)}}));
    }
    for (QTableWidgetItem* item : {effectItem, storageItem, carrierItem}) {
      item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    }
    table_->setItem(i, 0, effectItem);
    table_->setItem(i, 1, storageItem);
    table_->setItem(i, 2, carrierItem);
  }
  if (capabilities_ != nullptr) {
    capabilities_->setText(driverCapabilitySummary(targetDriverId().toStdString()));
  }
}

void InstrumentDestinationsDialog::updateApplicationLine() {
  if (application_ == nullptr) return;
  application_->setText(applicationSentenceFor(applicationName()));
}

QString InstrumentDestinationsDialog::summary() const {
  // THE READBACK IS THE WIDGETS' OWN STATE, not a second derivation: the target line comes from the
  // picker's current row, the eight rows come from the table's cells, and the application word is
  // recovered by matching the sentence the label actually shows. A table that stopped filling therefore
  // reads back empty cells rather than a plausible recomputation — the difference between evidence and a
  // recount. The one field that is not a widget read is `output`, which is the id the dialog was handed:
  // that IS the shell's fact and the line beside it shows only its title.
  //
  // ONE LINE, THEN EIGHT ROWS, exactly:
  //   target=<id> title="<title>" output="<id>" drivers=<n> rows=<n> application=<word>
  //   effect=<word> storage=<word> carrier=<text>
  QString target;
  QString title;
  if (target_ != nullptr) {
    const QVariant selected = target_->currentData();
    if (selected.isValid()) target = selected.toString();
    title = target_->currentText();
  }
  const auto cellText = [this](int row, int column) {
    const QTableWidgetItem* item = table_ != nullptr ? table_->item(row, column) : nullptr;
    return item != nullptr ? item->text() : QString();
  };
  QString out = QStringLiteral(
                    "target=%1 title=\"%2\" output=\"%3\" drivers=%4 rows=%5 application=%6\n")
                    .arg(target, title, QString::fromStdString(outputDriverId_))
                    .arg(target_ != nullptr ? target_->count() : 0)
                    .arg(table_ != nullptr ? table_->rowCount() : 0)
                    .arg(applicationWordFromLabel());
  // THE CAPABILITY SUMMARY is a label the dialog shows, not part of the table. It is read back here too
  // (newlines folded to " | ") so a headless check can assert the lines the user actually sees - e.g.
  // the measured N64 note-pool range rather than the old "16 voices".
  QString capabilities = capabilities_ != nullptr ? capabilities_->text() : QString();
  capabilities.replace(QLatin1Char('\n'), QLatin1String(" | "));
  out += QStringLiteral("capabilities=%1\n").arg(capabilities);
  // The sentence the dialog SHOWS (not a re-derived one): the headless check can prove its wording names
  // the real conversion target instead of a hard-coded FF7 stream.
  out += QStringLiteral("applicationSentence=%1\n").arg(application_ != nullptr ? application_->text() : QString());
  for (int row = 0; row < akseq::config::kInstrumentEffectCount; ++row) {
    out += QStringLiteral("effect=%1 storage=%2 carrier=%3\n")
               .arg(cellText(row, 0), cellText(row, 1), cellText(row, 2));
  }
  return out;
}

void InstrumentDestinationsDialog::setTargetDriverForCheck(const std::string& id) {
  if (target_ == nullptr) return;
  const QString wanted = QString::fromStdString(id);
  for (int index = 0; index < target_->count(); ++index) {
    if (target_->itemData(index).toString() != wanted) continue;
    // BLOCKED, because the refill below is the same work the signal handler does; letting the signal run
    // too would do it twice and change nothing.
    const QSignalBlocker blocker(target_);
    target_->setCurrentIndex(index);
    break;
  }
  // REFILLED UNCONDITIONALLY: if the id names no row the picker keeps its actual selection, and these two
  // calls leave the table and the sentence describing it rather than a stale earlier pick.
  rebuildDestTable();
  updateApplicationLine();
}

void InstrumentDestinationsDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

}  // namespace akseq::ui
