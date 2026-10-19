// ExportDialog — the one export modal (docs/17 §17.9.46).
//
// WHY ONE DIALOG. The user: "The Export entries under the File menu can be consolidated to just 'Export' and open
// the same modal." Four separate menu items meant the user had to know WHICH format answered their question
// before seeing what was available, and each opened a bare file picker with no say over the two things that
// actually change the output: how long to render and how long to fade. A tab per format makes the choice the
// first thing, and the metadata is asked once rather than not at all.
//
// THREE FORMATS, from the project's own existing exporters — nothing new is written here:
//
//   * PSF  — `exportPsf`, patches the edited song back into its container. Needs a source file, because a
//            MiniPSF's `_lib` tag names a companion that must sit beside it.
//   * MID/SF2 — `exportMidi` plus `exportSf2`. One tab because they are the two halves of "take this to another
//            sampler": the notes and the samples.
//   * WAV  — `exportWav`, which is where LENGTH and FADEOUT actually apply, since it renders audio.
//
// METADATA IS PREFILLED FROM THE SONG, as asked: "it should include metadata (prefilled with the song
// information of course) with song length, and fadeout time (automatically filled in based on song data
// again)". The length comes from the Player's own total, not from a count of ticks, so it is the same number the
// transport shows.

#pragma once

#include "theme.h"

#include <QDialog>

#include <string>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;

namespace akseq::ui {

// Which exporter the modal chose.
enum class ExportFormat {
  Psf,
  MidiSf2,
  Wav,
};

// WHAT THE HARDWARE-LIMIT MODAL DECIDED (docs/87 §3).
//
// The user's rule, verbatim: a song with more than the target's channels "should still work, but open a modal
// that warns that it cannot export more than 8 channels and it should only take the first 8 tracks. There can
// be an option that asks the user if they want to consolidate the tracks as best it can." So the modal has
// exactly three answers and the caller must not export on `Cancel`:
//
//   * `Cancel`      — write nothing;
//   * `FirstTracks` — write, and let the writer take the first N tracks (the S-DSP writer drops and counts the
//                     rest; the FF7-shaped model is untouched, so playback is unaffected);
//   * `Consolidate` — the core's `consolidateTracks` merges the parts first and the writer writes the merged
//                     sequence.
enum class ExportLimitDecision {
  Cancel,
  FirstTracks,
  Consolidate,
};

// THE MODAL ITSELF. Shown from the Export path AFTER the format/driver is known and BEFORE anything is
// written. It states the two limits the writer cannot honour (channel count, sample memory) and offers the
// consolidation option, which is a checkbox and is OFF by default — the user asked for the option, not for a
// default change of what gets written.
class ExportLimitDialog : public QDialog {
  Q_OBJECT

 public:
  // `channelBudget` is the chosen output target's hardware channel count; `trackCount` is the song's track
  // count; `estimatedAramBytes` / `aramLimitBytes` are the figures `MainWindow::aramFigures()` produced, so the
  // modal can never quote a different memory number than the ARAM pane above it.
  ExportLimitDialog(const Theme& theme, int channelBudget, int trackCount, long long estimatedAramBytes,
                    long long aramLimitBytes, QWidget* parent = nullptr);

  [[nodiscard]] ExportLimitDecision decision() const { return decision_; }
  // True when the user ticked "consolidate": meaningful only with `Consolidate`.
  [[nodiscard]] bool consolidateChecked() const;
  // Whether a caller must show this modal at all: more tracks than the target's channels, or an ARAM estimate
  // beyond its budget. Static so the decision is testable and the shell does not restate the thresholds.
  [[nodiscard]] static bool warnsFor(int channelBudget, int trackCount, long long estimatedAramBytes,
                                     long long aramLimitBytes);
  // One line for `--report` and the headless check: what the modal would say and what it returned.
  [[nodiscard]] QString summary() const;

  // The catalogue keys, named here so the shell's headless photograph and the modal cannot disagree.
  static constexpr const char* kTitleKey = "export.limit.title";
  static constexpr const char* kChannelsKey = "export.limit.channels";
  static constexpr const char* kMemoryKey = "export.limit.memory";
  static constexpr const char* kConsolidateKey = "export.limit.consolidate";
  static constexpr const char* kConsolidateHintKey = "export.limit.consolidate.hint";
  static constexpr const char* kNoteKey = "export.limit.note";

 private:
  Theme theme_;
  ExportLimitDecision decision_ = ExportLimitDecision::Cancel;
  QCheckBox* consolidate_ = nullptr;
  int channelBudget_ = 24;
  int trackCount_ = 0;
  long long estimatedAramBytes_ = 0;
  long long aramLimitBytes_ = 0;
};

class ExportDialog : public QDialog {
  Q_OBJECT

 public:
  // `songTitle` seeds the title field — the file's stem when a song is loaded, since that is what the file is
  // called and the best guess at what it IS. `lengthSeconds` seeds both the length and, halved and capped, the
  // fadeout: a song that loops wants a fade and one that ends does not, and starting at zero would mean every
  // user typing the same number.
  ExportDialog(const Theme& theme, const QString& songTitle, const QString& songSystem,
               double lengthSeconds, const QString& outputDriverId, QWidget* parent = nullptr);

  [[nodiscard]] ExportFormat format() const;
  [[nodiscard]] QString outputDriverId() const;
  [[nodiscard]] QString title() const;
  [[nodiscard]] QString artist() const;
  [[nodiscard]] QString comment() const;
  // Whether to write the sidecar/manifest halves where the format has them.
  [[nodiscard]] bool includeSf2() const;
  [[nodiscard]] double lengthSeconds() const;
  [[nodiscard]] double fadeSeconds() const;
  // WHICH OUTPUT DRIVER WRITES THE PSF (docs/83 §6). The list is `driver::outputDrivers()` - the plugin
  // registry - so it names exactly the encoders this build has. Meaningful only on the PSF tab; the
  // other formats ignore it (MIDI/WAV are not PSF containers).

  // THE FORMAT THE FIRST TAB NAMES RIGHT NOW: "SPC" when the selected output driver is an FF4/FF5/FF6
  // (SNES S-DSP) writer, "PSF" for a PlayStation writer. Read back by the headless check so the label the
  // user sees is asserted directly instead of being inferred from the code that changes it.
  [[nodiscard]] QString formatTabText() const;

  // CHECK SEAM: select an output driver by id through the REAL combo, i.e. through the same
  // `currentIndexChanged` connection a user's click runs, and return the format tab text afterwards. The
  // dynamic half of the retitling ("as the output-driver combo changes") cannot be photographed without
  // clicking, so this drives the control itself. An unknown id changes nothing.
  [[nodiscard]] QString selectOutputDriverForCheck(const QString& driverId);

  // THE DRIVER BASE AN SPC WRITER FOLLOWS, ASKED FOR INSIDE THIS MODAL.
  //
  // The user, 2026-10-18: "your exports for SPCs are open dialogue boxes, not save as dialogue boxes." The
  // FF4/FF5/FF6 writers follow the user's own UNEDITED `.spc` snapshot, and asking for it with an OPEN file
  // picker after Export made the export look like it was trying to open a file. So the base is chosen HERE,
  // in a "Driver base (.spc)" row, and OK is refused while a SNES writer has no usable base: the only file
  // dialog after pressing Export is then the Save As picker.
  //
  // `snapshotDriverId` / `snapshotLabel` describe the loaded document when its own game is the target (the
  // .spc's file name, or the song's own label for a synthesised ROM snapshot); `chosenPath` is a base
  // remembered from an earlier export or given with `--driver-base`; `startDir` is where Browse opens.
  void setDriverBaseSeed(const QString& snapshotDriverId, const QString& snapshotLabel,
                         const QString& chosenPath, const QString& startDir);
  // The base the user chose in this modal, or empty when the loaded snapshot supplies it.
  [[nodiscard]] QString driverBasePath() const { return driverBasePath_; }
  // CHECK SEAM: whether OK currently allows an export. The base row gates a SNES writer's export, so a check
  // can prove "no open picker can follow Export" without driving a modal.
  [[nodiscard]] bool exportAllowedForCheck() const;

  // One line for `--report` and the headless check: what this dialog would export.
  [[nodiscard]] QString summary() const;

  // The fadeout a song of this length should start with. A free function so the rule is one place and the
  // headless check can assert it without building a dialog.
  [[nodiscard]] static double defaultFadeFor(double lengthSeconds);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  // True when the output-driver combo's selected id is a registered SNES-family writer, i.e. the file
  // this dialog produces is a complete SPC snapshot rather than a PSF container.
  [[nodiscard]] bool selectedDriverIsSnes() const;
  // The header sentence and the first tab's title, re-applied when the selected writer changes.
  void syncFormatLabels();
  // True when the driver-base row's requirement is met: a chosen path, or the loaded document's own snapshot
  // when its game is the selected target.
  [[nodiscard]] bool hasUsableDriverBase() const;
  // Show/hide the row for the selected writer, fill it, and gate OK on it.
  void refreshDriverBaseRow();

  Theme theme_;
  QTabWidget* tabs_ = nullptr;
  QLabel* note_ = nullptr;
  QLineEdit* title_ = nullptr;
  QLineEdit* artist_ = nullptr;
  QLineEdit* comment_ = nullptr;
  QLabel* system_ = nullptr;
  QComboBox* outputDriver_ = nullptr;
  // THE DRIVER BASE ROW (SPC writers only): the label, the row (read-only path + Browse), and the red
  // "required" sentence shown while a SNES writer has no base.
  QLabel* driverBaseLabel_ = nullptr;
  QWidget* driverBaseRow_ = nullptr;
  QLineEdit* driverBaseEdit_ = nullptr;
  QLabel* driverBaseRequired_ = nullptr;
  QPushButton* okButton_ = nullptr;
  QString driverBasePath_;
  QString snapshotDriverId_;
  QString snapshotLabel_;
  QString driverBaseStartDir_;
  QCheckBox* includeSf2_ = nullptr;
  QSpinBox* length_ = nullptr;
  QSpinBox* fade_ = nullptr;
};

}  // namespace akseq::ui
