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

#include <string>

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QMouseEvent;
class QSpinBox;

namespace akseq::ui {

class MidiImportDialog : public QDialog {
  Q_OBJECT

 public:
  // `analysis` is the result of midi::analyzeMidiFile(); `targetDriverId` is the INITIAL output target —
  // the session's own when a song is loaded, the default otherwise — and the row is a PICKER, not a
  // readout: the registered output drivers are all selectable, because the card's MIDI route can run
  // with no session at all and the user's "the driver that the user will want to use" is a choice, not a
  // fact about the file. The capability table decides which families may be offered natively.
  // `libraryLabel` names the SF2 sound library the import will patch-match against, when one is loaded
  // (docs/153 §153.7).
  MidiImportDialog(const Theme& theme, akseq::midi::MidiAnalysis analysis,
                   std::string targetDriverId, const QString& libraryLabel = QString(),
                   QWidget* parent = nullptr);

  // The policies the user chose. Valid after Accepted.
  [[nodiscard]] const akseq::midi::MidiImportChoices& choices() const { return choices_; }

  // THE TARGET THE CONVERSION MUST RUN FOR: the picker's selection, which may differ from the id the
  // constructor was given. The caller both converts with it and adopts the session with it.
  [[nodiscard]] const std::string& targetDriverId() const { return targetDriverId_; }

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

  Theme theme_;
  akseq::midi::MidiAnalysis analysis_;
  std::string targetDriverId_;
  akseq::midi::MidiImportChoices choices_;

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
  // Set by showEvent (see the honest-minimum note there).
  bool minimumSizePinned_ = false;
  QString libraryLabel_;
};

}  // namespace akseq::ui

#endif  // AKSEQ_UI_MIDI_IMPORT_DIALOG_H
