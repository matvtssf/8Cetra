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

#include "akseq/export/hub_export.h"
#include "theme.h"

#include <QDialog>

#include <string>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;

namespace akseq::ui {

// THE MID/SF2 ADVANCED OPTIONS, IN THEIR OWN POPUP (docs/205).
//
// The one export modal is already tall, and the user's rule was explicit: "I don't want a scrolling modal so if
// it makes more sense to add these extra options to another popup modal, feel free." So the MID/SF2 tab carries
// one button and one summary line, and the eight choices live here in a compact grid that fits without a scroll
// area at any of the project's DPI targets.
//
// EVERY CONTROL IS A REAL CHOICE THE CENTRAL DOCUMENT CAN STATE. There is no "quality" slider and no hidden
// fallback: vibrato is CC1-with-baked-rate or sampled bends, the wheel range is the number RPN 0 carries, and
// the checkboxes decide which hub lanes are written as which MIDI construct.
class MidiSf2OptionsDialog : public QDialog {
  Q_OBJECT

 public:
  MidiSf2OptionsDialog(const Theme& theme, const akseq::exporter::MidiSf2ExportOptions& current,
                       QWidget* parent = nullptr);

  [[nodiscard]] akseq::exporter::MidiSf2ExportOptions options() const;
  // One line for the tab, the `--report` seam and the headless check: what this dialog would export.
  [[nodiscard]] QString summary() const;
  // The summary the tab shows for a given option set (also used before the dialog is ever opened).
  [[nodiscard]] static QString summaryFor(const akseq::exporter::MidiSf2ExportOptions& options);

  // The catalogue keys, named here so the tab, the dialog and the headless check cannot disagree.
  static constexpr const char* kTitleKey = "export.midi.options";
  static constexpr const char* kVibratoKey = "export.midi.vibrato";
  static constexpr const char* kModulationKey = "export.midi.vibrato.modulation";
  static constexpr const char* kWheelKey = "export.midi.vibrato.wheel";
  static constexpr const char* kBendRangeKey = "export.midi.bendRange";
  static constexpr const char* kBendRangeSuffixKey = "export.midi.bendRangeSuffix";
  static constexpr const char* kSlursKey = "export.midi.slurs";
  static constexpr const char* kSlidesKey = "export.midi.slides";
  static constexpr const char* kEnvelopesKey = "export.midi.envelopes";
  static constexpr const char* kVelocityKey = "export.midi.velocity";
  static constexpr const char* kVolumeSlidesKey = "export.midi.volumeSlides";
  static constexpr const char* kGmEffectsKey = "export.midi.gmEffects";
  static constexpr const char* kLoopMarkersKey = "export.midi.loopMarkers";
  static constexpr const char* kPercussionKey = "export.midi.percussion";
  static constexpr const char* kPercussionDrumKey = "export.midi.percussion.drumChannel";
  static constexpr const char* kPercussionTrackKey = "export.midi.percussion.trackChannels";
  static constexpr const char* kConsolidationKey = "export.midi.consolidation";
  static constexpr const char* kConsolidationOffKey = "export.midi.consolidation.off";
  static constexpr const char* kConsolidationPackIdleKey = "export.midi.consolidation.packIdle";
  static constexpr const char* kConsolidationMatchVolumePanKey = "export.midi.consolidation.matchVolumePan";
  static constexpr const char* kConsolidationSameInstrumentKey = "export.midi.consolidation.sameInstrument";
  static constexpr const char* kConsolidationShortOffKey = "export.midi.consolidation.short.off";
  static constexpr const char* kConsolidationShortPackIdleKey = "export.midi.consolidation.short.packIdle";
  static constexpr const char* kConsolidationShortMatchVolumePanKey =
      "export.midi.consolidation.short.matchVolumePan";
  static constexpr const char* kConsolidationShortSameInstrumentKey =
      "export.midi.consolidation.short.sameInstrument";
  static constexpr const char* kHintKey = "export.midi.optionsHint";
  static constexpr const char* kSummaryKey = "export.midi.summary";

 private:
  Theme theme_;
  QComboBox* vibrato_ = nullptr;
  QDoubleSpinBox* bendRange_ = nullptr;
  QCheckBox* slurs_ = nullptr;
  QCheckBox* slides_ = nullptr;
  QCheckBox* envelopes_ = nullptr;
  QCheckBox* velocity_ = nullptr;
  QCheckBox* volumeSlides_ = nullptr;
  QCheckBox* gmEffects_ = nullptr;
  QCheckBox* loopMarkers_ = nullptr;
  QComboBox* consolidation_ = nullptr;
  QComboBox* percussion_ = nullptr;
};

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
  // user typing the same number. `midiOptions` seeds the MID/SF2 tab's advanced options (the session's stored
  // preference), so the modal opens on what the user chose last rather than on a built-in default.
  ExportDialog(const Theme& theme, const QString& songTitle, const QString& songSystem,
               double lengthSeconds, const QString& outputDriverId,
               const akseq::exporter::MidiSf2ExportOptions& midiOptions = {},
               QWidget* parent = nullptr, const akseq::hub::HubScore* hubScore = nullptr);

  [[nodiscard]] ExportFormat format() const;
  [[nodiscard]] QString outputDriverId() const;
  [[nodiscard]] QString title() const;
  [[nodiscard]] QString artist() const;
  [[nodiscard]] QString comment() const;
  // Whether to write the sidecar/manifest halves where the format has them.
  [[nodiscard]] bool includeSf2() const;
  // THE MID/SF2 TAB'S ADVANCED CHOICES (docs/205). Read back by the export path so the pair is written with
  // exactly the options the user saw; the sub-dialog edits this copy, never the settings file directly.
  [[nodiscard]] const akseq::exporter::MidiSf2ExportOptions& midiSf2Options() const { return midiSf2Options_; }
  [[nodiscard]] double lengthSeconds() const;
  [[nodiscard]] double fadeSeconds() const;
  // WHICH OUTPUT DRIVER WRITES THE PSF (docs/83 §6). The list is `driver::outputDrivers()` - the plugin
  // registry - so it names exactly the encoders this build has. Meaningful only on the PSF tab; the
  // other formats ignore it (MIDI/WAV are not PSF containers).

  // THE FORMAT THE NATIVE TAB NAMES RIGHT NOW: "SPC" for an S-DSP snapshot writer, "IT MODULE" for the
  // Tracker writer, "PSF" for a PlayStation container writer. Empty when the output driver is read-only
  // (playback-only) and its native tab is absent. Read back by the headless checks so the label is
  // asserted directly instead of being inferred from the code that changes it.
  [[nodiscard]] QString formatTabText() const;

  // THE EXPORT USES THE DRIVER THE SESSION IS ALREADY IN; THE MODAL HAS NO DRIVER PICKER.
  //
  // The user's 2026-10-19 report: "in the export window 'Final Fantasy IV' has a drop down. Why is Music
  // System and Output driver listed? that is an artifact I don't want there. The export of this song will be
  // whatever driver is currently loaded." So the PSF tab carries one row - the Music system the loaded
  // driver belongs to - and no combo: `outputDriverId()` is the id the dialog was constructed with (the
  // session's target), not a user choice. This accessor exists for the check that asserts the control is
  // GONE, because a removed widget is otherwise invisible to a text report.
  [[nodiscard]] bool hasOutputDriverControlForCheck() const;

  // THE TEXT THE "MUSIC SYSTEM" ROW CURRENTLY SHOWS. It must name the writer the dialog would dispatch to
  // (an FF7 song converted under FF4 shows the FF4 system).
  [[nodiscard]] QString systemTextForCheck() const;

  // CHECK SEAM: whether OK currently allows an export. 8Cetra supplies the driver base for every SPC
  // writer silently (the user: "Remove the SPC injection stuff in the export modal"), so there is no
  // base row and no gate; this stays for the checks that assert exactly that.
  [[nodiscard]] bool exportAllowedForCheck() const;

  // Check whether the driver is unlocked for export.
  [[nodiscard]] bool isDriverUnlocked() const;

  // Whether to export as a self-contained PSF/SPC/USF or minified with companion library.
  [[nodiscard]] bool exportSelfContained() const;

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
  // Show only the form rows that apply to the active tab and native format.
  void syncTabRows();
  // THE CHANNEL-WRAP WARNING. Re-read whenever the MID/SF2 tab is shown or the advanced options change, so the
  // sentence describes the file the OK button would write right now. It is hidden on the other tabs and when the
  // song's melodic parts fit MIDI's fifteen channels.
  void refreshMidiWrapWarning();

  Theme theme_;
  QTabWidget* tabs_ = nullptr;
  QLabel* note_ = nullptr;
  QFormLayout* form_ = nullptr;
  QLineEdit* title_ = nullptr;
  QLineEdit* artist_ = nullptr;
  QLineEdit* comment_ = nullptr;
  QLabel* system_ = nullptr;
  // NO DRIVER COMBO: the export writes with the session's loaded driver (the user's 2026-10-19 report). The
  // id is kept so the format labels and the summary can still name the writer.
  QString outputDriverId_;
  // TRUE while the output driver has no native writer in this build (GC/XG/pending Capcom V3): the
  // native PSF/SPC/IT tab is not added, leaving only the format-independent MID/SF2 and WAV tabs.
  bool readOnly_ = false;
  QPushButton* okButton_ = nullptr;  // the OK button the (removed) base row used to gate
  QLabel* lockWarning_ = nullptr;
  QCheckBox* selfContainedCheck_ = nullptr;
  QCheckBox* includeSf2_ = nullptr;
  QPushButton* midiOptionsButton_ = nullptr;
  QLabel* midiOptionsSummary_ = nullptr;
  QHBoxLayout* midiOptionsRow_ = nullptr;
  QLabel* midiWrapWarning_ = nullptr;
  const akseq::hub::HubScore* hubScore_ = nullptr;
  akseq::exporter::MidiSf2ExportOptions midiSf2Options_;
  QSpinBox* length_ = nullptr;
  QSpinBox* fade_ = nullptr;
};

}  // namespace akseq::ui
