#include "help_dialogs.h"
#include "dialog_chrome.h"
#include "theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPushButton>
#include <QSpinBox>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#include <cstdlib>

#include <akseq/audio/audio_devices.h>
#include <akseq/base/debug_env.h>
#include <akseq/loc/loc.h>
#include <akseq/version.h>

namespace akseq::ui {

namespace {

QString locText(const char* key) {
  return QString::fromUtf8(akseq::loc::tr(key));
}

// The catalog sentence, with substitutions. `Substitution` is the catalog's own pair type
// (`akseq::loc::Substitution`); spelling it out rather than taking an initializer_list by a guessed
// type is what keeps this overload from colliding with the plain one.
QString locText(const char* key, std::initializer_list<akseq::loc::Substitution> subs) {
  return QString::fromUtf8(akseq::loc::tr(key, subs));
}

QHBoxLayout* makeHeaderRow(QDialog* dialog, const QString& title) {
  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);

  auto* titleLabel = new QLabel(title, dialog);
  titleLabel->setObjectName(QStringLiteral("dialogHeaderTitle"));
  topRow->addWidget(titleLabel);
  topRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(dialog);
  topRow->addWidget(closeBtn);

  return topRow;
}

// A section heading inside a tab: bold, and separated from the rows above it.
QLabel* sectionLabel(QWidget* parent, const QString& text) {
  auto* label = new QLabel(text, parent);
  QFont font = label->font();
  font.setBold(true);
  label->setFont(font);
  return label;
}

}  // namespace

// ============================================================================
// PreferencesDialog
// ============================================================================

PreferencesDialog::PreferencesDialog(const Theme& theme, const PreferencesState& current,
                                     const QString& liveStatus, const QString& mcpStatus,
                                     const QString& effectName, QWidget* parent)
    : QDialog(parent),
      theme_(theme),
      state_(current),
      initial_(current),
      liveStatus_(liveStatus),
      effectName_(effectName),
      mcpStatus_(mcpStatus) {
  setWindowTitle(locText("preferences.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(600, 560);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(14);

  column->addLayout(makeHeaderRow(this, locText("preferences.title")));

  auto* tabs = new QTabWidget(this);
  tabs->setObjectName(QStringLiteral("preferencesTabs"));
  tabs->tabBar()->setExpanding(false);
  tabs->tabBar()->setElideMode(Qt::ElideNone);
  tabs->tabBar()->setUsesScrollButtons(false);

  auto* hardware = new QWidget(tabs);
  buildHardwareTab(hardware);
  tabs->addTab(hardware, locText("preferences.hardware"));

  auto* mcp = new QWidget(tabs);
  buildMcpTab(mcp);
  tabs->addTab(mcp, locText("preferences.mcp"));

  auto* vst = new QWidget(tabs);
  buildVstTab(vst);
  tabs->addTab(vst, locText("preferences.vst"));

  auto* interface = new QWidget(tabs);
  buildInterfaceTab(interface);
  tabs->addTab(interface, locText("preferences.interface"));

  // A CAPTURE AID, INERT UNLESS SET. `--shot-dialog preferences` photographs whichever tab happens to
  // be first, and the other three are simple forms that a reviewer should still be able to see: a
  // screenshot is how this project catches a clipped row or an unreadable label, and a tab nobody can
  // photograph is a tab nobody looks at. Same rule as this tree's other check hooks — it changes
  // nothing a user can reach without setting the variable.
  {
    const std::string tabText = akseq::base::debugEnvValue("AKSEQ_PREFS_TAB");
    if (!tabText.empty()) {
      const int index = std::atoi(tabText.c_str());
      if (index >= 0 && index < tabs->count()) tabs->setCurrentIndex(index);
    }
  }

  column->addWidget(tabs, 1);

  // The buttons. "Restore defaults" is not an Apply by itself: it fills the fields, and the user still
  // confirms, so a stray click cannot silently replace every choice in the dialog.
  auto* buttons = new QDialogButtonBox(this);
  auto* defaultsBtn = buttons->addButton(locText("preferences.reset"),
                                         QDialogButtonBox::ResetRole);
  auto* cancelBtn = buttons->addButton(locText("dialog.cancel"), QDialogButtonBox::RejectRole);
  auto* applyBtn = buttons->addButton(locText("preferences.apply"), QDialogButtonBox::AcceptRole);
  applyBtn->setObjectName(QStringLiteral("primaryButton"));
  applyBtn->setDefault(true);
  connect(defaultsBtn, &QPushButton::clicked, this, [this]() {
    applyDefaults();
    readWidgetsIntoState();
  });
  connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
  connect(applyBtn, &QPushButton::clicked, this, [this]() {
    readWidgetsIntoState();
    accept();
  });
  column->addWidget(buttons);

  // Populate from the machine, after the widgets exist.
  refreshDevices();
}

void PreferencesDialog::buildHardwareTab(QWidget* page) {
  auto* layout = new QVBoxLayout(page);
  layout->setContentsMargins(12, 12, 12, 12);
  layout->setSpacing(10);

  auto* form = new QFormLayout();
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  form->setContentsMargins(0, 0, 0, 0);
  form->setHorizontalSpacing(16);
  form->setVerticalSpacing(9);
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);

  // DRIVER. ASIO appears only when this build carries the SDK; a build without it says so in the row
  // rather than offering a driver it cannot open.
  auto* driverCombo = new QComboBox(page);
#ifdef Q_OS_MACOS
  driverCombo->addItem(locText("preferences.driver.coreaudio"),
                       static_cast<int>(akseq::audio::DriverKind::Wasapi));
#else
  driverCombo->addItem(locText("preferences.driver.wasapi"),
                       static_cast<int>(akseq::audio::DriverKind::Wasapi));
  if (akseq::audio::asioAvailable()) {
    driverCombo->addItem(locText("preferences.driver.asio"),
                         static_cast<int>(akseq::audio::DriverKind::Asio));
  } else {
    driverCombo->addItem(locText("preferences.driver.asio.unavailable"), -1);
  }
#endif
  driverCombo_ = driverCombo;
  form->addRow(locText("preferences.driver"), driverCombo);

  auto* deviceCombo = new QComboBox(page);
  deviceCombo->setMinimumWidth(280);
  deviceCombo_ = deviceCombo;
  form->addRow(locText("preferences.output"), deviceCombo);

  auto* deviceNote = new QLabel(page);
  deviceNote->setObjectName(QStringLiteral("dialogNote"));
  deviceNote->setWordWrap(true);
  deviceNote_ = deviceNote;
  form->addRow(QString(), deviceNote);

  auto* rateCombo = new QComboBox(page);
  rateCombo_ = rateCombo;
  form->addRow(locText("preferences.rate"), rateCombo);

  auto* rateNote = new QLabel(page);
  rateNote->setObjectName(QStringLiteral("dialogNote"));
  rateNote->setWordWrap(true);
  rateNote_ = rateNote;
  form->addRow(QString(), rateNote);

  auto* bitsCombo = new QComboBox(page);
  bitsCombo->addItem(locText("preferences.bits.16"), 16);
  bitsCombo->addItem(locText("preferences.bits.24"), 24);
  bitsCombo_ = bitsCombo;
  form->addRow(locText("preferences.bits"), bitsCombo);

  auto* bufferCombo = new QComboBox(page);
  bufferCombo->addItem(locText("preferences.buffer.default"), 0);
  for (const unsigned frames : akseq::audio::offeredBufferSizes()) {
    bufferCombo->addItem(locText("preferences.buffer.frames",
                                 {{"frames", std::to_string(frames)}}),
                         static_cast<int>(frames));
  }
  bufferCombo_ = bufferCombo;
  form->addRow(locText("preferences.buffer"), bufferCombo);

  auto* qualityCombo = new QComboBox(page);
  qualityCombo->addItem(locText("preferences.quality.normal"),
                        static_cast<int>(akseq::audio::AudioQuality::Normal));
  qualityCombo->addItem(locText("preferences.quality.high"),
                        static_cast<int>(akseq::audio::AudioQuality::High));
  qualityCombo_ = qualityCombo;
  form->addRow(locText("preferences.quality"), qualityCombo);

  auto* midiInCombo = new QComboBox(page);
  midiInCombo->setMinimumWidth(280);
  midiInCombo_ = midiInCombo;
  form->addRow(locText("preferences.midi.in"), midiInCombo);

  auto* midiOutCombo = new QComboBox(page);
  midiOutCombo->setMinimumWidth(280);
  midiOutCombo_ = midiOutCombo;
  form->addRow(locText("preferences.midi.out"), midiOutCombo);

  layout->addLayout(form);

  auto* qualityNote = new QLabel(locText("preferences.quality.hint"), page);
  qualityNote->setObjectName(QStringLiteral("dialogNote"));
  qualityNote->setWordWrap(true);
  layout->addWidget(qualityNote);

  layout->addSpacing(4);
  layout->addWidget(sectionLabel(page, locText("preferences.status")));
  auto* status = new QLabel(page);
  status->setObjectName(QStringLiteral("dialogNote"));
  status->setWordWrap(true);
  status->setText(liveStatus_.isEmpty() ? locText("preferences.status.unknown") : liveStatus_);
  statusLabel_ = status;
  layout->addWidget(status);
  layout->addStretch(1);

  // The MIDI ports are filled here rather than in refreshDevices: they do not depend on the audio
  // driver, and re-enumerating them on every driver change would be work with no visible effect.
  midiInCombo->addItem(locText("preferences.midi.none"), QString());
  for (const auto& port : akseq::audio::enumerateMidiInputs()) {
    midiInCombo->addItem(QString::fromStdString(port.name), QString::fromStdString(port.name));
  }
  midiOutCombo->addItem(locText("preferences.midi.none"), QString());
  for (const auto& port : akseq::audio::enumerateMidiOutputs()) {
    midiOutCombo->addItem(QString::fromStdString(port.name), QString::fromStdString(port.name));
  }

  // Selections, from the state the application is in now. A stored port that is no longer installed
  // simply leaves the combo on "None" - the state is kept, so plugging it back in restores the choice.
  const int driverIndex = driverCombo->findData(static_cast<int>(state_.driver));
  driverCombo->setCurrentIndex(driverIndex >= 0 ? driverIndex
                                                : (akseq::audio::asioAvailable() ? 0 : 0));
  const int bitsIndex = bitsCombo->findData(static_cast<int>(state_.bitsPerSample));
  bitsCombo->setCurrentIndex(bitsIndex >= 0 ? bitsIndex : 0);
  const int bufferIndex = bufferCombo->findData(static_cast<int>(state_.bufferFrames));
  bufferCombo->setCurrentIndex(bufferIndex >= 0 ? bufferIndex : 0);
  const int qualityIndex = qualityCombo->findData(static_cast<int>(state_.quality));
  qualityCombo->setCurrentIndex(qualityIndex >= 0 ? qualityIndex : 0);
  const int midiInIndex = midiInCombo->findData(QString::fromStdString(state_.midiInput));
  midiInCombo->setCurrentIndex(midiInIndex >= 0 ? midiInIndex : 0);
  const int midiOutIndex = midiOutCombo->findData(QString::fromStdString(state_.midiOutput));
  midiOutCombo->setCurrentIndex(midiOutIndex >= 0 ? midiOutIndex : 0);

  // CHANGING THE DRIVER OR THE DEVICE OR THE WIDTH RE-PROBES. The sample rates an endpoint accepts are
  // a property of the endpoint at the width being asked for, so the list follows the selection rather
  // than being fixed when the dialog opens.
  connect(driverCombo, &QComboBox::currentIndexChanged, this, [this](int) { refreshDevices(); });
  connect(deviceCombo, &QComboBox::currentIndexChanged, this, [this](int) {
    refreshSampleRates();
  });
  connect(bitsCombo, &QComboBox::currentIndexChanged, this, [this](int) {
    refreshSampleRates();
  });
}

void PreferencesDialog::buildMcpTab(QWidget* page) {
  auto* layout = new QVBoxLayout(page);
  layout->setContentsMargins(12, 12, 12, 12);
  layout->setSpacing(10);

  auto* enable = new QCheckBox(locText("preferences.mcp.enable"), page);
  enable->setChecked(state_.mcpActive);
  enable->setObjectName(QStringLiteral("preferencesMcpEnable"));
  layout->addWidget(enable);

  auto* form = new QFormLayout();
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  form->setHorizontalSpacing(16);
  form->setVerticalSpacing(9);
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);

  // THE ADDRESS IS A READ-ONLY FACT, NOT A SETTING. The transport binds loopback only — that is a
  // deliberate property of the seam (`ui/mcp/akseq_mcp.h`: "A peer that is not 127.0.0.1 is closed
  // without being served"), so offering an editable address would be offering a control that cannot
  // take effect. The row still exists because "which address is it on?" is a question a user asks.
  auto* address = new QLabel(locText("preferences.mcp.address.value"), page);
  address->setObjectName(QStringLiteral("dialogNote"));
  form->addRow(locText("preferences.mcp.address"), address);

  auto* port = new QSpinBox(page);
  port->setRange(1024, 65535);
  port->setValue(state_.mcpPort > 0 ? state_.mcpPort : 3456);
  port->setObjectName(QStringLiteral("preferencesMcpPort"));
  form->addRow(locText("preferences.mcp.port"), port);

  layout->addLayout(form);

  auto* portNote = new QLabel(locText("preferences.mcp.port.hint"), page);
  portNote->setObjectName(QStringLiteral("dialogNote"));
  portNote->setWordWrap(true);
  layout->addWidget(portNote);

  layout->addSpacing(4);
  layout->addWidget(sectionLabel(page, locText("preferences.status")));
  // THE SERVER'S OWN ANSWER, not a guess from the checkbox: the checkbox is what the user ASKED for,
  // and the status is what the listener is actually doing. They differ exactly when a start failed, and
  // that is the case a user needs to see.
  auto* status = new QLabel(
      mcpStatus_.isEmpty() ? locText("preferences.mcp.status.unknown") : mcpStatus_, page);
  status->setObjectName(QStringLiteral("preferencesMcpStatus"));
  status->setWordWrap(true);
  layout->addWidget(status);
  layout->addStretch(1);

  // Port 0 in the state means "never configured": the spin box shows the default and Apply writes it.
  connect(enable, &QCheckBox::toggled, port, &QWidget::setEnabled);
  port->setEnabled(enable->isChecked());
}

void PreferencesDialog::buildVstTab(QWidget* page) {
  auto* layout = new QVBoxLayout(page);
  layout->setContentsMargins(12, 12, 12, 12);
  layout->setSpacing(10);

  auto* enable = new QCheckBox(locText("preferences.vst.enable"), page);
  enable->setChecked(state_.vstBridgeEnabled);
  enable->setObjectName(QStringLiteral("preferencesVstEnable"));
  layout->addWidget(enable);

  auto* installRow = new QHBoxLayout();
  auto* install = new QPushButton(locText("preferences.vst.install"), page);
  install->setObjectName(QStringLiteral("preferencesVstInstall"));
  // THE BUTTON IS PRESENT AND HONEST. It reports what the bridge would do and does not pretend to
  // have done it: there is no VST3 to install yet, and a button that silently did nothing would read
  // as a bug in the app rather than as a feature that has not shipped.
  connect(install, &QPushButton::clicked, this, [this]() {
    if (auto* label = findChild<QLabel*>(QStringLiteral("preferencesVstNote"))) {
      label->setText(locText("preferences.vst.install.result"));
    }
  });
  installRow->addWidget(install);
  installRow->addStretch(1);
  layout->addLayout(installRow);

  auto* note = new QLabel(locText("preferences.vst.install.hint"), page);
  note->setObjectName(QStringLiteral("preferencesVstNote"));
  note->setWordWrap(true);
  layout->addWidget(note);

  layout->addSpacing(4);
  auto* form = new QFormLayout();
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  form->setHorizontalSpacing(16);
  form->setVerticalSpacing(9);
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
  auto* connection = new QLabel(locText("preferences.vst.notImplemented"), page);
  connection->setObjectName(QStringLiteral("dialogNote"));
  connection->setWordWrap(true);
  form->addRow(locText("preferences.vst.connection"), connection);
  layout->addLayout(form);

  layout->addStretch(1);
  connect(enable, &QCheckBox::toggled, install, &QWidget::setEnabled);
  install->setEnabled(enable->isChecked());
}

void PreferencesDialog::buildInterfaceTab(QWidget* page) {
  auto* layout = new QVBoxLayout(page);
  layout->setContentsMargins(12, 12, 12, 12);
  layout->setSpacing(10);

  auto* form = new QFormLayout();
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  form->setHorizontalSpacing(16);
  form->setVerticalSpacing(9);
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);

  auto* language = new QComboBox(page);
  language->addItem(locText("preferences.language.en"), QStringLiteral("en"));
  language->addItem(locText("preferences.language.ja"), QStringLiteral("ja"));
  language->setObjectName(QStringLiteral("preferencesLanguage"));
  const int languageIndex = language->findData(QString::fromStdString(state_.locale));
  language->setCurrentIndex(languageIndex >= 0 ? languageIndex : 0);
  form->addRow(locText("preferences.language"), language);

  // DELIBERATELY NOT HERE: a "tag code page" row. The settings file has carried that field since the
  // Win32 shell and NOTHING reads it — no decode path consults it — so a control for it would be a
  // switch that changes a number in a file and nothing a user can see or hear. A preferences pane must
  // not offer choices that do nothing; when the decode path honours the field, the row comes back.
  auto* reverb = new QSpinBox(page);
  reverb->setRange(0, 400);
  reverb->setValue(state_.reverbWet);
  reverb->setSuffix(QStringLiteral(" %"));
  reverb->setObjectName(QStringLiteral("preferencesReverbWet"));
  form->addRow(locText("preferences.reverb", {{"effect", effectName_.toStdString()}}), reverb);

  // ---- THE METRONOME (the user, 2026-10-24) ----
  // Three rows, in the order the user asked for them: the switch, the sound set, then the count-in. They are the same
  // three things the transport's metronome button is: a switch, a sound and a start.
  auto* metronomeOn = new QCheckBox(locText("preferences.metronome"), page);
  metronomeOn->setObjectName(QStringLiteral("preferencesMetronomeOn"));
  metronomeOn->setChecked(state_.metronomeOn);
  form->addRow(QString(), metronomeOn);

  auto* metronomeSounds = new QComboBox(page);
  metronomeSounds->setObjectName(QStringLiteral("preferencesMetronomeSounds"));
  metronomeSounds->addItem(locText("preferences.metronome.nostalgic"), QStringLiteral("nostalgic"));
  metronomeSounds->addItem(locText("preferences.metronome.beep"), QStringLiteral("beep"));
  {
    const int index = metronomeSounds->findData(QString::fromStdString(state_.metronomeSounds));
    metronomeSounds->setCurrentIndex(index >= 0 ? index : 0);
  }
  form->addRow(locText("preferences.metronome.sounds"), metronomeSounds);

  auto* leadIn = new QSpinBox(page);
  leadIn->setObjectName(QStringLiteral("preferencesMetronomeLeadIn"));
  leadIn->setRange(0, 8);
  leadIn->setValue(state_.metronomeLeadIn);
  // THE SPACE IS IN THE CODE, not in the catalog: catalog values are trimmed, so a leading space in the string
  // arrives as "0bar(s)".
  leadIn->setSuffix(QStringLiteral(" ") + locText("preferences.metronome.leadIn.unit"));
  leadIn->setToolTip(locText("preferences.metronome.leadIn.hint"));
  form->addRow(locText("preferences.metronome.leadIn"), leadIn);

  auto* autosaveEnable = new QCheckBox(locText("preferences.autosave.enable"), page);
  autosaveEnable->setObjectName(QStringLiteral("preferencesAutosaveEnable"));
  autosaveEnable->setChecked(state_.autosaveEnabled);
  autosaveEnable->setToolTip(locText("preferences.autosave.hint"));
  form->addRow(QString(), autosaveEnable);

  auto* autosaveInterval = new QSpinBox(page);
  autosaveInterval->setObjectName(QStringLiteral("preferencesAutosaveInterval"));
  autosaveInterval->setRange(1, 120);
  autosaveInterval->setValue(std::clamp(state_.autosaveIntervalMinutes, 1, 120));
  autosaveInterval->setSuffix(QStringLiteral(" ") + locText("preferences.autosave.minutes"));
  autosaveInterval->setToolTip(locText("preferences.autosave.hint"));
  autosaveInterval->setEnabled(state_.autosaveEnabled);
  connect(autosaveEnable, &QCheckBox::toggled, autosaveInterval, &QWidget::setEnabled);
  form->addRow(locText("preferences.autosave.interval"), autosaveInterval);

  auto* embedSamples = new QCheckBox(locText("preferences.project.embedSamples"), page);
  embedSamples->setObjectName(QStringLiteral("preferencesProjectEmbedSamples"));
  embedSamples->setChecked(state_.projectEmbedSamples);
  form->addRow(QString(), embedSamples);

  auto* clearRecentRow = new QHBoxLayout();
  clearRecentRow->setContentsMargins(0, 0, 0, 0);
  clearRecentRow->setSpacing(8);
  auto* clearRecent = new QPushButton(locText("preferences.recent.clear"), page);
  clearRecent->setObjectName(QStringLiteral("preferencesClearRecent"));
  auto* clearRecentNote = new QLabel(page);
  clearRecentNote->setObjectName(QStringLiteral("dialogNote"));
  clearRecentRow->addWidget(clearRecent);
  clearRecentRow->addWidget(clearRecentNote, 1);
  connect(clearRecent, &QPushButton::clicked, this, [this, clearRecent, clearRecentNote]() {
    state_.clearRecentRequested = true;
    clearRecent->setEnabled(false);
    clearRecentNote->setText(locText("preferences.recent.cleared"));
  });
  form->addRow(locText("preferences.recent"), clearRecentRow);

  layout->addLayout(form);

  auto* note = new QLabel(locText("preferences.interface.hint", {{"effect", effectName_.toStdString()}}),
                          page);
  note->setObjectName(QStringLiteral("dialogNote"));
  note->setWordWrap(true);
  layout->addWidget(note);
  layout->addStretch(1);
}

void PreferencesDialog::refreshDevices() {
  auto* driverCombo = static_cast<QComboBox*>(driverCombo_);
  auto* deviceCombo = static_cast<QComboBox*>(deviceCombo_);
  auto* deviceNote = static_cast<QLabel*>(deviceNote_);
  if (driverCombo == nullptr || deviceCombo == nullptr) return;

  const int driverData = driverCombo->currentData().toInt();
  if (driverData < 0) {
    // The ASIO row of a build without the SDK. Selecting it is a statement of intent, not a config.
    deviceCombo->clear();
    deviceCombo->addItem(locText("preferences.device.asioUnavailable"));
    deviceCombo->setEnabled(false);
    if (deviceNote != nullptr) deviceNote->setText(locText("preferences.device.asioUnavailable.hint"));
    state_.driver = akseq::audio::DriverKind::Wasapi;
    refreshSampleRates();
    return;
  }

  state_.driver = static_cast<akseq::audio::DriverKind>(driverData);
  devices_ = akseq::audio::enumerateOutputDevices(state_.driver);

  const QSignalBlocker block(deviceCombo);
  deviceCombo->clear();
  if (devices_.empty()) {
    // AN EMPTY LIST IS SAID, NOT FILLED. A placeholder row here would be a device the user can select
    // and cannot play through, which is worse than being told there is none.
    deviceCombo->addItem(state_.driver == akseq::audio::DriverKind::Asio
                             ? locText("preferences.device.noAsio")
                             : locText("preferences.device.none"));
    deviceCombo->setEnabled(false);
    if (deviceNote != nullptr) {
      deviceNote->setText(state_.driver == akseq::audio::DriverKind::Asio
                              ? locText("preferences.device.noAsio.hint")
                              : locText("preferences.device.none.hint"));
    }
  } else {
    deviceCombo->setEnabled(true);
    for (const auto& device : devices_) {
      QString label = QString::fromStdString(device.name);
      if (!device.detail.empty()) {
        label += QStringLiteral("  \u2014  ") + QString::fromStdString(device.detail);
      }
      if (device.isDefault) label += QStringLiteral("  (") + locText("preferences.device.default") + QLatin1Char(')');
      deviceCombo->addItem(label, QString::fromStdString(device.id));
    }
    int wanted = -1;
    if (!state_.deviceId.empty()) {
      wanted = deviceCombo->findData(QString::fromStdString(state_.deviceId));
    }
    if (wanted < 0) {
      // The "system default" is an explicit choice, and it is the empty id: the first row is the
      // device Windows currently considers default, but the CHOICE "follow the system default" is a
      // different thing and it is what an empty id means.
      deviceCombo->insertItem(0, locText("preferences.device.systemDefault"), QString());
      wanted = 0;
    }
    deviceCombo->setCurrentIndex(wanted);
    if (deviceNote != nullptr) {
#ifdef Q_OS_MACOS
      QString note = locText("preferences.device.count.mac",
                             {{"count", std::to_string(devices_.size())}});
#else
      QString note = locText("preferences.device.count",
                             {{"count", std::to_string(devices_.size())}});
#endif
      deviceNote->setText(note);
    }
  }
  refreshSampleRates();
}

void PreferencesDialog::refreshSampleRates() {
  auto* rateCombo = static_cast<QComboBox*>(rateCombo_);
  auto* rateNote = static_cast<QLabel*>(rateNote_);
  auto* deviceCombo = static_cast<QComboBox*>(deviceCombo_);
  auto* bitsCombo = static_cast<QComboBox*>(bitsCombo_);
  if (rateCombo == nullptr || deviceCombo == nullptr || bitsCombo == nullptr) return;

  const QString deviceId = deviceCombo->currentData().toString();
  const unsigned bits = static_cast<unsigned>(bitsCombo->currentData().toInt());

  deviceRates_.clear();
  if (deviceCombo->isEnabled()) {
    // THE DEVICE'S OWN ANSWER, probed at the width being asked for. This is what makes the list
    // trustworthy: a rate that appears here is one the endpoint said it accepts.
    deviceRates_ = akseq::audio::probeSampleRates(
        state_.driver, deviceId.toStdString(), bits == 24 ? 24u : 16u);
  }

  const QSignalBlocker block(rateCombo);
  rateCombo->clear();

  const bool asio = state_.driver == akseq::audio::DriverKind::Asio;
  if (asio) {
    // THE ASIO "DRIVER DEFAULT" ROW, which is the user's own spec for this pane: an ASIO driver's
    // clock belongs to the interface and its control panel, so "leave it where the driver has it" is
    // a real and often the right choice. It is stored as rate 0 and resolved when the stream opens.
    rateCombo->addItem(locText("preferences.rate.driverDefault"), 0);
  }

  const std::vector<unsigned> rates = deviceRates_.empty() ? akseq::audio::offeredSampleRates()
                                                           : deviceRates_;
  for (const unsigned rate : rates) {
    rateCombo->addItem(locText("preferences.rate.hz", {{"rate", std::to_string(rate)}}),
                       static_cast<int>(rate));
  }
  // THE RATE IN FORCE IS ALWAYS IN THE LIST, even when the device did not report it.
  //
  // Without this the combo silently snapped to the device's first reported rate while the session was
  // running at the stored one, so the pane showed 48000 for a stream at 44100 and an Apply that touched
  // nothing else would have committed a change the user never made. The current setting is a fact about
  // the session and belongs on screen; the note below still says which rates the DEVICE reported, which
  // is what tells the user whether their choice will be accepted or converted.
  if (state_.sampleRate != 0 && rateCombo->findData(static_cast<int>(state_.sampleRate)) < 0) {
    rateCombo->addItem(locText("preferences.rate.hz", {{"rate", std::to_string(state_.sampleRate)}}),
                       static_cast<int>(state_.sampleRate));
  }
  int wanted = rateCombo->findData(static_cast<int>(state_.sampleRate));
  if (wanted < 0) wanted = 0;
  rateCombo->setCurrentIndex(wanted);

  if (rateNote != nullptr) {
    if (deviceRates_.empty() && deviceCombo->isEnabled()) {
      // The probe answers nothing for a device that would not open; say so and be explicit that the
      // ladder below is the pane's offer rather than the device's report.
      rateNote->setText(asio ? locText("preferences.rate.unreported.asio")
                             : locText("preferences.rate.unreported"));
    } else {
      QStringList list;
      for (const unsigned rate : deviceRates_) list << QString::number(rate);
      rateNote->setText(list.isEmpty() ? locText("preferences.rate.unreported")
                                       : locText("preferences.rate.supported",
                                                 {{"rates", list.join(QStringLiteral(", ")).toStdString()}}));
    }
  }
}

void PreferencesDialog::readWidgetsIntoState() {
  auto* driverCombo = static_cast<QComboBox*>(driverCombo_);
  auto* deviceCombo = static_cast<QComboBox*>(deviceCombo_);
  auto* rateCombo = static_cast<QComboBox*>(rateCombo_);
  auto* bitsCombo = static_cast<QComboBox*>(bitsCombo_);
  auto* bufferCombo = static_cast<QComboBox*>(bufferCombo_);
  auto* qualityCombo = static_cast<QComboBox*>(qualityCombo_);
  auto* midiInCombo = static_cast<QComboBox*>(midiInCombo_);
  auto* midiOutCombo = static_cast<QComboBox*>(midiOutCombo_);

  const int driverData = driverCombo != nullptr ? driverCombo->currentData().toInt() : 0;
  state_.driver = driverData < 0 ? akseq::audio::DriverKind::Wasapi
                                 : static_cast<akseq::audio::DriverKind>(driverData);
  state_.deviceId = deviceCombo != nullptr && deviceCombo->isEnabled()
                        ? deviceCombo->currentData().toString().toStdString()
                        : std::string();
  if (rateCombo != nullptr) state_.sampleRate = static_cast<unsigned>(rateCombo->currentData().toInt());
  if (bitsCombo != nullptr) state_.bitsPerSample = static_cast<unsigned>(bitsCombo->currentData().toInt());
  if (bufferCombo != nullptr) {
    state_.bufferFrames = static_cast<unsigned>(bufferCombo->currentData().toInt());
  }
  if (qualityCombo != nullptr) {
    state_.quality = static_cast<akseq::audio::AudioQuality>(qualityCombo->currentData().toInt());
  }
  if (midiInCombo != nullptr) state_.midiInput = midiInCombo->currentData().toString().toStdString();
  if (midiOutCombo != nullptr) {
    state_.midiOutput = midiOutCombo->currentData().toString().toStdString();
  }

  if (auto* enable = findChild<QCheckBox*>(QStringLiteral("preferencesMcpEnable"))) {
    state_.mcpActive = enable->isChecked();
  }
  if (auto* port = findChild<QSpinBox*>(QStringLiteral("preferencesMcpPort"))) {
    state_.mcpPort = port->value();
  }
  if (auto* enable = findChild<QCheckBox*>(QStringLiteral("preferencesVstEnable"))) {
    state_.vstBridgeEnabled = enable->isChecked();
  }
  if (auto* language = findChild<QComboBox*>(QStringLiteral("preferencesLanguage"))) {
    state_.locale = language->currentData().toString().toStdString();
  }
  if (auto* reverb = findChild<QSpinBox*>(QStringLiteral("preferencesReverbWet"))) {
    state_.reverbWet = reverb->value();
  }
  if (auto* on = findChild<QCheckBox*>(QStringLiteral("preferencesMetronomeOn"))) {
    state_.metronomeOn = on->isChecked();
  }
  if (auto* sounds = findChild<QComboBox*>(QStringLiteral("preferencesMetronomeSounds"))) {
    state_.metronomeSounds = sounds->currentData().toString().toStdString();
  }
  if (auto* leadIn = findChild<QSpinBox*>(QStringLiteral("preferencesMetronomeLeadIn"))) {
    state_.metronomeLeadIn = leadIn->value();
  }
  if (auto* autosave = findChild<QCheckBox*>(QStringLiteral("preferencesAutosaveEnable"))) {
    state_.autosaveEnabled = autosave->isChecked();
  }
  if (auto* interval = findChild<QSpinBox*>(QStringLiteral("preferencesAutosaveInterval"))) {
    state_.autosaveIntervalMinutes = std::clamp(interval->value(), 1, 120);
  }
  if (auto* embed = findChild<QCheckBox*>(QStringLiteral("preferencesProjectEmbedSamples"))) {
    state_.projectEmbedSamples = embed->isChecked();
  }

  // WHETHER THE STREAM HAS TO BE RE-OPENED. A rate, a device, a driver, a width, a period or a quality
  // change all mean a new device stream; the locale and the reverb level do not. The shell uses this
  // rather than restarting audio on every Apply, because a restart re-loads the Player.
  audioChanged_ = state_.driver != initial_.driver || state_.deviceId != initial_.deviceId ||
                  state_.sampleRate != initial_.sampleRate ||
                  state_.bitsPerSample != initial_.bitsPerSample ||
                  state_.bufferFrames != initial_.bufferFrames || state_.quality != initial_.quality;
}

void PreferencesDialog::applyDefaults() {
  auto* driverCombo = static_cast<QComboBox*>(driverCombo_);
  auto* deviceCombo = static_cast<QComboBox*>(deviceCombo_);
  auto* rateCombo = static_cast<QComboBox*>(rateCombo_);
  auto* bitsCombo = static_cast<QComboBox*>(bitsCombo_);
  auto* bufferCombo = static_cast<QComboBox*>(bufferCombo_);
  auto* qualityCombo = static_cast<QComboBox*>(qualityCombo_);
  auto* midiInCombo = static_cast<QComboBox*>(midiInCombo_);
  auto* midiOutCombo = static_cast<QComboBox*>(midiOutCombo_);

  // THE DEFAULTS ARE THE PRE-PANE BEHAVIOUR: WASAPI on the system default endpoint at 44.1 kHz, 16
  // bits, the backend's own period, Normal quality, no MIDI ports. Restoring them is what "restore
  // defaults" has to mean for a user who broke something and wants the app back.
  if (driverCombo != nullptr) driverCombo->setCurrentIndex(0);
  if (deviceCombo != nullptr && deviceCombo->isEnabled()) deviceCombo->setCurrentIndex(0);
  refreshSampleRates();
  if (rateCombo != nullptr) {
    const int index = rateCombo->findData(44100);
    rateCombo->setCurrentIndex(index >= 0 ? index : 0);
  }
  if (bitsCombo != nullptr) bitsCombo->setCurrentIndex(0);
  if (bufferCombo != nullptr) bufferCombo->setCurrentIndex(0);
  if (qualityCombo != nullptr) qualityCombo->setCurrentIndex(0);
  if (midiInCombo != nullptr) midiInCombo->setCurrentIndex(0);
  if (midiOutCombo != nullptr) midiOutCombo->setCurrentIndex(0);

  if (auto* enable = findChild<QCheckBox*>(QStringLiteral("preferencesMcpEnable"))) {
    enable->setChecked(false);
  }
  if (auto* enable = findChild<QCheckBox*>(QStringLiteral("preferencesVstEnable"))) {
    enable->setChecked(false);
  }
  if (auto* reverb = findChild<QSpinBox*>(QStringLiteral("preferencesReverbWet"))) {
    reverb->setValue(100);
  }
  if (auto* autosave = findChild<QCheckBox*>(QStringLiteral("preferencesAutosaveEnable"))) {
    autosave->setChecked(true);
  }
  if (auto* interval = findChild<QSpinBox*>(QStringLiteral("preferencesAutosaveInterval"))) {
    interval->setValue(10);
  }
  if (auto* embed = findChild<QCheckBox*>(QStringLiteral("preferencesProjectEmbedSamples"))) {
    embed->setChecked(true);
  }
}

void PreferencesDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

// ---- the headless check's view of the pane -----------------------------------------------------

int PreferencesDialog::deviceCountForCheck() const {
  auto* combo = static_cast<const QComboBox*>(deviceCombo_);
  return combo == nullptr ? 0 : combo->count();
}

QString PreferencesDialog::deviceLabelForCheck(int index) const {
  auto* combo = static_cast<const QComboBox*>(deviceCombo_);
  if (combo == nullptr || index < 0 || index >= combo->count()) return QString();
  return combo->itemText(index);
}

bool PreferencesDialog::deviceControlEnabledForCheck() const {
  auto* combo = static_cast<const QComboBox*>(deviceCombo_);
  return combo != nullptr && combo->isEnabled();
}

int PreferencesDialog::sampleRateCountForCheck() const {
  auto* combo = static_cast<const QComboBox*>(rateCombo_);
  return combo == nullptr ? 0 : combo->count();
}

void PreferencesDialog::chooseDriverForCheck(akseq::audio::DriverKind driver) {
  auto* combo = static_cast<QComboBox*>(driverCombo_);
  if (combo == nullptr) return;
  const int index = combo->findData(static_cast<int>(driver));
  if (index >= 0) combo->setCurrentIndex(index);  // the signal rebuilds the device list
}

// ============================================================================
// AboutDialog
// ============================================================================

AboutDialog::AboutDialog(const Theme& theme, QWidget* parent, bool expandStory)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(locText("about.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  // FIXED IN BOTH STATES: the story expands INSIDE this footprint and never resizes the modal,
  // which is why the collapsed view stays compact and the detail lives behind the link.
  setFixedSize(560, 540);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(14);

  column->addLayout(makeHeaderRow(this, locText("about.title")));

  auto* card = new QFrame(this);
  card->setObjectName(QStringLiteral("dialogCard"));
  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(18, 16, 18, 16);
  cardLayout->setSpacing(8);

  auto* appName = new QLabel(QStringLiteral("8Cetra"), card);
  QFont nameFont = appName->font();
  nameFont.setPointSize(nameFont.pointSize() + 4);
  nameFont.setBold(true);
  appName->setFont(nameFont);
  cardLayout->addWidget(appName);

  const std::string versionStr =
      akseq::loc::tr("about.version", {{"version", std::string(akseq::version::kDisplayString)}});
  auto* versionLabel = new QLabel(QString::fromUtf8(versionStr), card);
  versionLabel->setObjectName(QStringLiteral("dialogNote"));
  cardLayout->addWidget(versionLabel);

  cardLayout->addSpacing(4);

  auto* descLabel = new QLabel(locText("about.description"), card);
  descLabel->setWordWrap(true);
  cardLayout->addWidget(descLabel);

  cardLayout->addSpacing(4);

  auto* buildLabel = new QLabel(locText("about.build"), card);
  buildLabel->setObjectName(QStringLiteral("dialogNote"));
  cardLayout->addWidget(buildLabel);

  cardLayout->addSpacing(4);

  auto* devLabel = new QLabel(locText("about.dev.line"), card);
  devLabel->setObjectName(QStringLiteral("dialogNote"));
  devLabel->setWordWrap(true);
  cardLayout->addWidget(devLabel);

  auto* storyLink = new QLabel(card);
  storyLink->setTextFormat(Qt::RichText);
  storyLink->setTextInteractionFlags(Qt::TextBrowserInteraction);
  storyLink->setText(
      QStringLiteral("<a href=\"#story\">%1</a>").arg(locText("about.more.link")));
  cardLayout->addWidget(storyLink);

  // The full story — how this was made, the acknowledgements, the licence — is built once, hidden,
  // and opens INSIDE the space the modal already had. The paragraphs stay in the locale catalog
  // like every other user-visible string; the HTML here is only the wrapping.
  auto* story = new QTextBrowser(card);
  story->setObjectName(QStringLiteral("aboutStory"));
  story->setOpenExternalLinks(false);
  story->setFrameShape(QFrame::NoFrame);
  story->setVisible(false);
  {
    QString html = QStringLiteral("<html><body>");
    html += QStringLiteral("<b>%1</b>").arg(locText("about.story.heading").toHtmlEscaped());
    for (const char* k : {"about.story.origin", "about.story.dev", "about.story.slop", "about.story.tools"}) {
      html += QStringLiteral("<p>%1</p>").arg(locText(k).toHtmlEscaped());
    }
    // ONE ENTRY PER KIND OF DEBT, and the three that matter are separated because they are not the
    // same claim. `sources` is what was READ (other people's projects and documentation). `code` is
    // what was DERIVED from someone else's implementation and still lives in our source as a port or
    // a transcription -- if that paragraph says something different from what the file headers say,
    // the file header is right and this is the defect. `oracles` is what was MEASURED against and
    // ships nothing. Adding a source means adding a key here and in both locale catalogs; locgen
    // refuses a catalog whose key sets disagree, so the translation cannot be forgotten silently.
    html += QStringLiteral("<b>%1</b>").arg(locText("about.ack.heading").toHtmlEscaped());
    // A NAMED ANCHOR before the FIRST paragraph, for the capture aid below: the acknowledgements sit
    // below the fold in a 540px modal, so `about-expanded` scrolls here rather than photographing the
    // story's opening paragraph. It is a position marker only and renders nothing.
    html += QStringLiteral("<a name=\"ack\"></a>");
    for (const char* k : {"about.ack.sources", "about.ack.code", "about.ack.oracles"}) {
      html += QStringLiteral("<p>%1</p>").arg(locText(k).toHtmlEscaped());
    }
    html += QStringLiteral("<b>%1</b>").arg(locText("about.license.heading").toHtmlEscaped());
    html += QStringLiteral("<p>%1</p>").arg(locText("about.license.body").toHtmlEscaped());
    html += QStringLiteral("<p><i>%1</i></p>").arg(locText("about.disclaimer").toHtmlEscaped());
    html += QStringLiteral("</body></html>");
    story->setHtml(html);
  }
  cardLayout->addWidget(story, 3);

  connect(storyLink, &QLabel::linkActivated, story, [story, storyLink]() {
    const bool showing = !story->isVisible();
    story->setVisible(showing);
    storyLink->setText(QStringLiteral("<a href=\"#story\">%1</a>").arg(
        locText(showing ? "about.less.link" : "about.more.link")));
  });

  // THE CAPTURE AID (see the header): opened HERE rather than by a synthetic click, so a screenshot
  // shows exactly the widget the link controls. `cardLayout->addStretch(1)` used to come next, and it
  // is contended with the browser: the story expands into the row the stretch was taking.
  if (expandStory) {
    story->setVisible(true);
    storyLink->setText(
        QStringLiteral("<a href=\"#story\">%1</a>").arg(locText("about.less.link")));
    // The layout has to exist before the browser has a viewport to scroll in, so the scroll is
    // DEFERRED one turn of the event loop rather than silently doing nothing on a 0-height widget.
    QTimer::singleShot(0, story, [story]() { story->scrollToAnchor(QStringLiteral("ack")); });
  }

  cardLayout->addStretch(1);
  column->addWidget(card, 1);

  auto* buttons = new QDialogButtonBox(this);
  auto* closeBtn = buttons->addButton(locText("dialog.close"), QDialogButtonBox::AcceptRole);
  closeBtn->setObjectName(QStringLiteral("primaryButton"));
  closeBtn->setDefault(true);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
}

void AboutDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

// ============================================================================
// HelpDialog
// ============================================================================

HelpDialog::HelpDialog(const Theme& theme, QWidget* parent)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(locText("help.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(540, 420);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);

  column->addLayout(makeHeaderRow(this, locText("help.title")));

  auto* card = new QFrame(this);
  card->setObjectName(QStringLiteral("dialogCard"));
  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(16, 14, 16, 14);
  cardLayout->setSpacing(10);

  // Keyboard section
  auto* keysTitle = new QLabel(locText("help.keys"), card);
  QFont boldFont = keysTitle->font();
  boldFont.setBold(true);
  keysTitle->setFont(boldFont);
  cardLayout->addWidget(keysTitle);

  const char* keyEntries[] = {
      "help.keys.1",
      "help.keys.2",
      "help.keys.3",
      "help.keys.4",
      "help.keys.5",
  };
  for (const char* k : keyEntries) {
    auto* item = new QLabel(locText(k), card);
    item->setWordWrap(true);
    cardLayout->addWidget(item);
  }

  cardLayout->addSpacing(6);

  // Mouse section
  auto* mouseTitle = new QLabel(locText("help.mouse"), card);
  mouseTitle->setFont(boldFont);
  cardLayout->addWidget(mouseTitle);

  const char* mouseEntries[] = {
      "help.mouse.1",
      "help.mouse.2",
      "help.mouse.3",
      "help.mouse.4",
  };
  for (const char* m : mouseEntries) {
    auto* item = new QLabel(locText(m), card);
    item->setWordWrap(true);
    cardLayout->addWidget(item);
  }

  cardLayout->addStretch(1);
  column->addWidget(card, 1);

  auto* buttons = new QDialogButtonBox(this);
  auto* closeBtn = buttons->addButton(locText("dialog.close"), QDialogButtonBox::AcceptRole);
  closeBtn->setObjectName(QStringLiteral("primaryButton"));
  closeBtn->setDefault(true);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
}

void HelpDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

// ============================================================================
// RecoveryDialog
// ============================================================================

RecoveryDialog::RecoveryDialog(const Theme& theme,
                               const std::vector<akseq::project::RecoveryEntry>& entries,
                               QWidget* parent)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(locText("recovery.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(560, 380);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);

  column->addLayout(makeHeaderRow(this, locText("recovery.title")));

  auto* card = new QFrame(this);
  card->setObjectName(QStringLiteral("dialogCard"));
  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(16, 14, 16, 14);
  cardLayout->setSpacing(10);

  auto* intro = new QLabel(locText("recovery.intro"), card);
  intro->setObjectName(QStringLiteral("dialogNote"));
  intro->setWordWrap(true);
  cardLayout->addWidget(intro);

  auto* list = new QListWidget(card);
  list->setObjectName(QStringLiteral("recoveryList"));
  for (const auto& entry : entries) {
    const QString title = entry.meta.songTitle.empty()
                              ? locText("recovery.item.untitled")
                              : QString::fromUtf8(entry.meta.songTitle);
    const QString when =
        entry.meta.savedUnixSeconds > 0
            ? QDateTime::fromSecsSinceEpoch(entry.meta.savedUnixSeconds)
                  .toLocalTime()
                  .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
            : QStringLiteral("-");
    QString line = QStringLiteral("%1  (%2)").arg(title, when);
    if (!entry.meta.sourceDriver.empty() || !entry.meta.targetDriver.empty()) {
      line += QStringLiteral("\n  %1 -> %2")
                  .arg(QString::fromStdString(entry.meta.sourceDriver),
                       QString::fromStdString(entry.meta.targetDriver));
    }
    if (!entry.meta.projectPath.empty()) {
      line += QStringLiteral("\n  %1").arg(QString::fromUtf8(entry.meta.projectPath));
    }
    list->addItem(line);
  }
  if (list->count() > 0) list->setCurrentRow(0);
  listWidget_ = list;
  cardLayout->addWidget(list, 1);

  column->addWidget(card, 1);

  auto* buttons = new QDialogButtonBox(this);
  auto* laterBtn = buttons->addButton(locText("recovery.later"), QDialogButtonBox::RejectRole);
  auto* discardBtn = buttons->addButton(locText("recovery.discard"), QDialogButtonBox::DestructiveRole);
  auto* recoverBtn = buttons->addButton(locText("recovery.recover"), QDialogButtonBox::AcceptRole);
  recoverBtn->setObjectName(QStringLiteral("primaryButton"));
  recoverBtn->setDefault(true);
  recoverBtn->setEnabled(list->count() > 0);
  discardBtn->setEnabled(list->count() > 0);

  connect(list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
    action_ = Action::Recover;
    accept();
  });
  connect(laterBtn, &QPushButton::clicked, this, [this]() {
    action_ = Action::Later;
    reject();
  });
  connect(discardBtn, &QPushButton::clicked, this, [this]() {
    action_ = Action::Discard;
    accept();
  });
  connect(recoverBtn, &QPushButton::clicked, this, [this]() {
    action_ = Action::Recover;
    accept();
  });
  column->addWidget(buttons);
}

int RecoveryDialog::selectedIndex() const {
  auto* list = static_cast<const QListWidget*>(listWidget_);
  return list == nullptr ? -1 : list->currentRow();
}

void RecoveryDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

}  // namespace akseq::ui
