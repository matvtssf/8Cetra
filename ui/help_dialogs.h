#pragma once

#include <QDialog>
#include <QString>
#include <QStringList>

#include <string>
#include <vector>

#include <akseq/audio/audio_devices.h>
#include <akseq/project/recovery.h>

namespace akseq::ui {

struct Theme;

// WHAT THE PREFERENCES PANE COLLECTS, as plain data.
//
// The dialog does not touch the application's state: it fills this struct and the shell decides what to
// do with it. That keeps three things true at once — the dialog is testable on its own, the shell has
// ONE place that applies a settings change, and a cancelled dialog cannot half-apply anything.
//
// EVERY FIELD IS A STABLE ID OR A NUMBER, never a translated row label: the driver is
// `DriverKind`, the quality is an enum, the device is the id the OS reports. The pane's own text lives
// in the catalog and is resolved at paint time.
struct PreferencesState {
  // ---- hardware ----
  akseq::audio::DriverKind driver = akseq::audio::DriverKind::Wasapi;
  std::string deviceId;       // empty = the system default output
  unsigned sampleRate = 44100;  // 0 = the ASIO driver's own rate
  unsigned bitsPerSample = 16;  // 16 or 24
  unsigned bufferFrames = 0;    // 0 = the backend's default period
  akseq::audio::AudioQuality quality = akseq::audio::AudioQuality::Normal;
  std::string midiInput;   // the port's own name, or empty for "none"
  std::string midiOutput;

  // ---- the MCP debug seam ----
  bool mcpActive = false;
  int mcpPort = 3456;

  // ---- the VST bridge (a placeholder until the bridge exists) ----
  bool vstBridgeEnabled = false;
  std::string vstBridgeInstallPath;

  // ---- interface ----
  std::string locale = "en";        // "en" | "ja"
  int reverbWet = 100;

  // ---- the metronome (the user, 2026-10-24: "add an enable metronome button too, and a selection for using nostalgic
  // sounds, or regular beep track. Also add an option for a measure/bar lead in and let the user enter a number") ----
  bool metronomeOn = false;
  std::string metronomeSounds = "nostalgic";  // "nostalgic" (the FF5 WAVs) | "beep"
  int metronomeLeadIn = 0;                    // measures of count-in before the song starts, 0 = none
  bool autosaveEnabled = true;
  int autosaveIntervalMinutes = 10;
  bool projectEmbedSamples = true;
  bool clearRecentRequested = false;          // set by Preferences > Interface > Clear button
};

// The Preferences dialog, opened from the side rail's gear and from Options -> Preferences.
//
// IT IS BUILT FROM LIVE HARDWARE. The driver list, the output devices, the sample rates a device
// reports and the MIDI ports are all enumerated from the operating system when the dialog opens, and
// the sample-rate list is re-probed when the device selection changes — so what a user picks from is
// what their machine actually has. A machine with no devices says so rather than showing a placeholder
// row, which is the one thing a settings pane must never do: a fabricated device is indistinguishable
// from a real one and makes "which card is this?" unanswerable.
class PreferencesDialog : public QDialog {
  Q_OBJECT

 public:
  // `current` is the state the application is in now; `liveStatus` is the running stream's own
  // description (or why it is silent), shown as the Status line so the pane and the transport cannot
  // disagree about what is open. `mcpStatus` is the server's own answer from the session — "running on
  // port 3456", "stopped", or the reason it could not start. `effectName` is the song-level effect's word
  // in the running driver's hardware ("Reverb" on a PS target, "Echo" on a Super Famicom one): the wet-level
  // preference scales that effect, so the row must name the one the session actually plays.
  PreferencesDialog(const Theme& theme, const PreferencesState& current, const QString& liveStatus,
                    const QString& mcpStatus, const QString& effectName, QWidget* parent = nullptr);

  // What the user chose. Only meaningful after `exec()` returned Accepted.
  [[nodiscard]] const PreferencesState& state() const { return state_; }
  // Whether anything that needs the audio device to be re-opened changed. The shell uses this to decide
  // whether to restart the stream rather than restarting it on every Apply.
  [[nodiscard]] bool audioChanged() const { return audioChanged_; }

  // ---- the headless check's view of the pane ---------------------------------------------------
  //
  // A CHECK HAS TO BE ABLE TO SEE THE ROWS, or "the pane lists the machine's real devices" is a claim
  // about a screenshot. These expose exactly the three facts a screenshot is used to judge — how many
  // devices are on offer, what the first one is called, and whether the control is usable at all — so a
  // headless run can compare them against `akseq::audio::enumerateOutputDevices` and fail if the pane
  // ever invents a row.
  [[nodiscard]] int deviceCountForCheck() const;
  [[nodiscard]] QString deviceLabelForCheck(int index) const;
  [[nodiscard]] bool deviceControlEnabledForCheck() const;
  [[nodiscard]] int sampleRateCountForCheck() const;
  // Select a driver as a user would, so a check can walk the ASIO path without a mouse.
  void chooseDriverForCheck(akseq::audio::DriverKind driver);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  void buildHardwareTab(QWidget* page);
  void buildMcpTab(QWidget* page);
  void buildVstTab(QWidget* page);
  void buildInterfaceTab(QWidget* page);
  // Re-enumerate the devices of the chosen driver and rebuild the dependent combos. Called on open and
  // whenever the driver changes.
  void refreshDevices();
  // Re-probe the selected device's rates. Called when the device or the bit depth changes, because a
  // device's accepted rates depend on the width being asked for.
  void refreshSampleRates();
  void readWidgetsIntoState();
  void applyDefaults();

  const Theme& theme_;
  PreferencesState state_;
  PreferencesState initial_;
  bool audioChanged_ = false;
  QString liveStatus_;
  // The running driver's word for the song-level effect, used by the wet-level row and its note.
  QString effectName_;

  void* driverCombo_ = nullptr;
  void* deviceCombo_ = nullptr;
  void* rateCombo_ = nullptr;
  void* bitsCombo_ = nullptr;
  void* bufferCombo_ = nullptr;
  void* qualityCombo_ = nullptr;
  void* midiInCombo_ = nullptr;
  void* midiOutCombo_ = nullptr;
  void* deviceNote_ = nullptr;
  void* statusLabel_ = nullptr;
  void* rateNote_ = nullptr;
  QString mcpStatus_;

  // The devices currently listed, in combo order, so the selection can be turned back into an id.
  std::vector<akseq::audio::OutputDeviceInfo> devices_;
  // The rates the selected device reported; empty when it reported none.
  std::vector<unsigned> deviceRates_;
};

// The About dialog, opened from Help -> About.
// Displays the application name, pre-1.0 version string, description, and build metadata.
//
// `expandStory` opens the "full story" browser on construction. It exists for `--shot-dialog
// about-expanded` (a capture aid, reachable from no menu): the acknowledgements, the licence and the
// disclaimer are only in that browser, so it is the only way a screenshot can show them. The default
// is the state a user opens the dialog in.
class AboutDialog : public QDialog {
  Q_OBJECT

 public:
  explicit AboutDialog(const Theme& theme, QWidget* parent = nullptr, bool expandStory = false);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  const Theme& theme_;
};

// The Help dialog (controls and shortcuts), opened from Help -> Help... or F1.
class HelpDialog : public QDialog {
  Q_OBJECT

 public:
  explicit HelpDialog(const Theme& theme, QWidget* parent = nullptr);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  const Theme& theme_;
};

// Startup crash recovery prompt showing unsaved sessions whose owning PIDs exited abnormally.
class RecoveryDialog : public QDialog {
  Q_OBJECT

 public:
  enum class Action { Later, Recover, Discard };

  RecoveryDialog(const Theme& theme,
                 const std::vector<akseq::project::RecoveryEntry>& entries,
                 QWidget* parent = nullptr);

  [[nodiscard]] Action action() const { return action_; }
  [[nodiscard]] int selectedIndex() const;

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  const Theme& theme_;
  Action action_ = Action::Later;
  void* listWidget_ = nullptr;
};

}  // namespace akseq::ui
