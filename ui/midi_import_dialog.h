// Akao Sequencer — the MIDI import optimization modal (docs/153 §153.2/§153.3).
//
// WHAT IT IS FOR. A MIDI file is a performance description: volume/expression ramps, pitch-bend
// gestures, delayed vibrato, repeated bars, patch changes. The importer can either BAKE that movement
// into levels and notes, or use the drivers' own effects (fades, LFOs, slides, loops). Which is better
// depends on the target, the song and the user's intent, so this dialog shows what the file contains and
// lets the user choose per family; the import then converts with exactly those choices.
//
// THE SCREEN IS HONEST ABOUT WHAT IS WIRED. Only the families whose converters have landed get controls;
// the rest are reported in the detection pane ("aftertouch: 12 events ... dropped") so nothing is hidden
// and nothing is promised. As the remaining converters land, their rows gain controls in this dialog.
//
// CONVENTIONS CARRIED FROM THE OTHER MODALS: frameless with its own title row and drag strip, colours
// only through `Theme::dialogStyleSheet()`, every string from the catalogue (en + ja), one modal close
// button from dialog_chrome.h, and `exec()` + a result readback (no live model mutation from a dialog).

#ifndef AKSEQ_UI_MIDI_IMPORT_DIALOG_H
#define AKSEQ_UI_MIDI_IMPORT_DIALOG_H

#include "akseq/midi/midi_import.h"

#include "theme.h"

#include <QDialog>
#include <QString>

#include <memory>
#include <string>

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QMouseEvent;
class QSpinBox;

namespace akseq::sf2 {
struct Sf2ImportResult;
}

namespace akseq::ui {

class MidiImportDialog : public QDialog {
  Q_OBJECT

 public:
  // `analysis` is the result of midi::analyzeMidiFile(); `targetDriverId` is the INITIAL output target —
  // the session's own when a song is loaded, the default otherwise — and the row is a PICKER, not a
  // readout: the registered output drivers are all selectable, because the card's MIDI route can run
  // with no session at all and the user's "the driver that the user will want to use" is a choice, not a
  // fact about the file. The capability table decides which families may be offered natively.
  //
  // `midiFilePath` is the file the analysis came from: the Sound library row re-runs the analysis with
  // the new catalogue, and that needs the path (docs/160 §160.3).
  //
  // `currentModel` is the catalogue the caller already resolved for the target — the "Current instrument
  // list" entry means exactly this model, and `currentCatalogueLabel` is its English diagnostic name (the
  // FF7 catalogue's file, "the session instrument list", ...), which the note and the conversion report
  // print. The dialog never guesses a caller's catalogue: it shows what it was handed and names it.
  MidiImportDialog(const Theme& theme, akseq::midi::MidiAnalysis analysis,
                   std::string targetDriverId, QString midiFilePath,
                   akseq::config::InstrumentModel currentModel,
                   const QString& currentCatalogueLabel = QString(), QWidget* parent = nullptr);

  // The policies the user chose. Valid after Accepted.
  [[nodiscard]] const akseq::midi::MidiImportChoices& choices() const { return choices_; }

  // THE TARGET THE CONVERSION MUST RUN FOR: the picker's selection, which may differ from the id the
  // constructor was given. The caller both converts with it and adopts the session with it.
  [[nodiscard]] const std::string& targetDriverId() const { return targetDriverId_; }

  // THE CATALOGUE THE CONVERSION MUST PATCH-MATCH AGAINST, which is the Sound library row's answer and
  // not necessarily the model the constructor was given (the user can import a SoundFont or pick the
  // standard GM numbering). The caller converts with THIS model (docs/160 §160.2/§160.3).
  [[nodiscard]] const akseq::config::InstrumentModel& effectivePatchModel() const { return *patchModel_; }

  // The SoundFont the user imported from inside this modal, if any. The caller adopts it as the
  // session's sound library exactly like File > Import SoundFont (docs/160 §160.3).
  [[nodiscard]] std::shared_ptr<const akseq::sf2::Sf2ImportResult> soundFontLibrary() const {
    return soundFont_;
  }

  // One line for `--report` and the headless shot check: what the dialog would import with.
  [[nodiscard]] QString summary() const;

 protected:
  void mousePressEvent(QMouseEvent* event) override;
  void showEvent(QShowEvent* event) override;

 private:
  void applyPreset(int presetIndex);
  void readControlsIntoChoices();
  void buildTargetLine();
  // THE TARGET-DEPENDENT HALF OF THE CONSTRUCTOR, so changing the picker can re-run it: the availability
  // flags, every row's enable/tooltip state, and the budget line. The file's own facts (what was detected)
  // do not depend on the target, so the analysis is not re-run — only what the target offers is recomputed.
  void refreshForTarget();
  [[nodiscard]] QString calibrationSummary() const;
  // THE DETECTED PANE HAS ONE BUILDER. The constructor and a Sound library change both rebuild it from
  // `analysis_`, so the pane a change produces cannot drift from the pane the modal opened with.
  void rebuildDetectedPane();
  // THE SOUND LIBRARY ROW (docs/160 §160.3): choosing an entry re-decides the catalogue patch matching
  // uses, and a SoundFont entry opens the `.sf2` picker immediately. Failure or cancel puts the combo back
  // on the previous entry, so the row always shows the catalogue actually in force.
  void onLibrarySourceChanged(int index);
  // One sentence under the row: which catalogue is in force and how much of it declares a GM patch, or
  // that the catalogue cannot resolve an import at all (warning colour through `theme_`).
  void rebuildLibraryNote();
  // A failed pick (or a SoundFont that cannot be used) is written into the note in the warning colour,
  // because the combo has already gone back to the catalogue in force: silence would read as a no-op.
  void showLibraryFailure(const QString& detail);
  [[nodiscard]] QString patchCatalogueLabel() const;

  Theme theme_;
  akseq::midi::MidiAnalysis analysis_;
  std::string targetDriverId_;
  akseq::midi::MidiImportChoices choices_;
  // THE FILE THE ANALYSIS CAME FROM, kept for the re-analysis a library change runs (same file, same
  // target, new catalogue — the pane and the conversion cannot then disagree about a channel's program).
  QString midiFilePath_;
  // The caller's catalogue ("Current instrument list") and its diagnostic label, plus the standard GM
  // model and any SoundFont imported from inside the modal. `patchModel_` POINTS AT the active one, so
  // `effectivePatchModel()` hands the caller the same object the analysis and the note were built from.
  akseq::config::InstrumentModel currentModel_;
  akseq::config::InstrumentModel gmModel_;
  QString currentCatalogueLabel_;
  std::shared_ptr<const akseq::sf2::Sf2ImportResult> soundFont_;
  QString soundFontPath_;
  const akseq::config::InstrumentModel* patchModel_ = nullptr;
  int libraryPreviousIndex_ = 0;
  bool libraryRevert_ = false;

  QComboBox* preset_ = nullptr;
  QComboBox* targetDriver_ = nullptr;
  QComboBox* levels_ = nullptr;
  QComboBox* reverb_ = nullptr;
  QCheckBox* markers_ = nullptr;
  // CC 1 vibrato mapping (docs/153 §153.3): the choice, its delay mode, the custom delay, and whether the
  // controller keeps setting the depth after the arm.
  QComboBox* vibrato_ = nullptr;
  QComboBox* vibratoDelay_ = nullptr;
  QSpinBox* vibratoCustomDelay_ = nullptr;
  QCheckBox* vibratoDepthFollows_ = nullptr;
  int detectedVibratoDelay_ = 0;
  bool vibratoDetected_ = false;
  bool vibratoNativeAvailable_ = false;
  // Pitch-bend slides (docs/153 §153.3): instant steps (the old behaviour) or one length-carrying 0xA4.
  QComboBox* pitch_ = nullptr;
  bool pitchSlideDetected_ = false;
  bool pitchSlideAvailable_ = false;
  // Sustain pedal, aftertouch and legato (docs/153 §153.3).
  QComboBox* sustain_ = nullptr;
  QComboBox* aftertouch_ = nullptr;
  QComboBox* legato_ = nullptr;
  // AUTO-SLUR (docs/153 §153.11k): the user's strings/brass/winds inference. Its own row because it is
  // not CC 68 legato - the file carries no legato state at all and the converter infers it from the notes.
  QComboBox* autoSlur_ = nullptr;
  bool sustainDetected_ = false;
  bool sustainNativeAvailable_ = false;
  bool aftertouchDetected_ = false;
  bool aftertouchAvailable_ = false;
  bool legatoDetected_ = false;
  bool legatoAvailable_ = false;
  // Repeated bars / the file's song loop (docs/153 §153.6).
  QComboBox* repeats_ = nullptr;
  QCheckBox* loopMarkers_ = nullptr;
  QSpinBox* minPasses_ = nullptr;
  bool repeatsAvailable_ = false;
  bool loopDetected_ = false;
  QLabel* budget_ = nullptr;
  QPlainTextEdit* detected_ = nullptr;
  // THE SOUND LIBRARY ROW (docs/160 §160.3): the entry picker and its note, under the Output driver.
  // Entry 0 is the caller's current list, 1 is a SoundFont imported from inside this modal, 2 is the
  // standard GM numbering; `libraryPreviousIndex_` is what a failed pick/cancel reverts to.
  QComboBox* librarySource_ = nullptr;
  QLabel* libraryNote_ = nullptr;
  // Set by showEvent (see the honest-minimum note there).
  bool minimumSizePinned_ = false;
};

}  // namespace akseq::ui

#endif  // AKSEQ_UI_MIDI_IMPORT_DIALOG_H
