// InstrumentDestinationsDialog — the instrument tab's EFFECT DESTINATIONS report, moved into a modal.
//
// WHY IT MOVED. The user: "The Effect Destinations looks like an informational panel. While it's important
// information, we should likely move it to a modal because it's making the instrument pane messy." The pane
// therefore keeps one button, and this dialog owns the OUTPUT driver line, the TARGET driver picker, the
// eight-row EFFECT | STORAGE | CARRIER table and the APPLICATION sentence that used to sit under it.
//
// READ-ONLY, AND THAT IS THE POINT. The two things a user can do here are choose a target driver (a
// comparison, not an edit) and close the dialog. Nothing in this dialog writes to the song: the table is a
// capability report built from `config::planInstrumentEffects()` and the driver profiles, and the sentence
// states what a conversion would do with the values. The bake belongs to the FF8/FF9 importers, which own
// the note-to-record knowledge and the stream, so there is deliberately no bake action here.
//
// THE TWO DRIVERS ARE DIFFERENT FACTS. OUTPUT DRIVER is the driver this session actually plays — the
// shell's truth, handed to the constructor and never guessed here. TARGET DRIVER is the comparison tool:
// every registered driver is listed because every one has a capability profile, and the table and the
// sentence are always about the SELECTED target.
//
// ONE DERIVATION, LIKE THE PANE IT CAME FROM. The table fill, the APPLICATION sentence and `summary()`'s
// `application=` word all read the selected target's profile through `targetProfile()`; the verdict comes
// from `config::instrumentEffectApplication()` (the OUTPUT-WRITER REGISTRY, not canBakeFor): every row
// native -> "native"; a writable output writer -> "encoded"; a registered read-only writer ->
// "playbackOnly"; no writer -> "noEncoder". The last sentence names the driver the registry really
// converts to, never a hard-coded FF7 stream. A headless readback therefore cannot state a verdict the
// screen is not showing.
//
// HEADLESS READBACK. `summary()` prints one line, the capability summary, the sentence and the rows:
//
//   target=ff7 title="FINAL FANTASY VII" output="ff7" drivers=39 rows=8 application=encoded
//   capabilities=... | ...                       (the capability label, newlines folded to " | ")
//   applicationSentence=...                      (the sentence the label shows)
//   effect=VOLUME storage=BAKED carrier=baked as ...
//   ... eight rows, one per instrument effect ...
//
// `target` is the selected target's stable driver id, `title` its displayed catalogue title, `output` the
// driver id the dialog was handed, `drivers` the picker's row count, `rows` the table's row count and
// `application` the writer-registry word. Each row is the TABLE's own cell text (the localized EFFECT and
// STORAGE words and the CARRIER sentence), so a table that stopped filling reads back empty cells instead
// of a plausible second derivation. This is what the Lead's `--selftest-ui` destination check reads.
//
// `setTargetDriverForCheck()` exists for that check: it moves the picker without a mouse and performs the
// same refill the picker's own signal performs, so the table and the sentence can be shown to FOLLOW the
// selection rather than merely to have been built once.

#pragma once

#include "theme.h"

#include "akseq/config/instrument_standard.h"

#include <QDialog>
#include <QString>

#include <string>

class QComboBox;
class QLabel;
class QTableWidget;

namespace akseq::ui {

class InstrumentDestinationsDialog : public QDialog {
  Q_OBJECT

 public:
  // `outputDriverId` is the driver the SESSION plays (the shell's fact, the same id the instrument pane is
  // given by `setOutputDriverId`): it is resolved to its catalogue title for the OUTPUT DRIVER line, and it
  // is the initial TARGET selection. An id the registry does not know is a real state — a settings file
  // naming a removed driver — and reads as the catalog's "unknown driver" rather than inventing a title.
  //
  // `kind` selects the profile column the table is built from: a melodic region and a drum record answer
  // differently on the same driver (FF7's kit carries attenuation and pan natively, its melodic bank
  // carries neither), so the caller passes the kind the instrument pane is showing.
  InstrumentDestinationsDialog(const Theme& theme, const std::string& outputDriverId,
                               akseq::config::InstrumentKind kind, QWidget* parent = nullptr);

  // SEE THE HEADER COMMENT FOR THE EXACT FORMAT. One line plus the eight table rows; the fields come from
  // the dialog's own widgets, not from a second planning pass.
  [[nodiscard]] QString summary() const;

  // SELECT A TARGET DRIVER WITHOUT A MOUSE. The signal is blocked because this function performs the same
  // table/sentence refill the signal handler does — a double refill would be wasted work, not a different
  // result. An id that names no row changes nothing and the table keeps describing the actual selection,
  // so the readback says what is on screen rather than what the caller asked for.
  void setTargetDriverForCheck(const std::string& id);

 protected:
  // The frameless-dialog drag strip, the same one DriverChangeDialog/AboutDialog use: a dialog with no
  // caption still has to be movable.
  void mousePressEvent(QMouseEvent* event) override;

 private:
  // The selected target's stable id, or the default driver's when the picker is somehow empty.
  [[nodiscard]] QString targetDriverId() const;
  // The selected target's capability profile. Unknown ids fall back to the default profile, which is the
  // same fallback the pane used and is unreachable from the picker (it only lists registry rows).
  [[nodiscard]] const akseq::config::DriverInstrumentProfile& targetProfile() const;
  // "native" / "encoded" / "playbackOnly" / "noEncoder", from the output-writer registry.
  [[nodiscard]] QString applicationName() const;
  // The localized sentence for one of those three words; the third names the target driver's title.
  [[nodiscard]] QString applicationSentenceFor(const QString& application) const;
  // The application word recovered from the sentence the label is SHOWING, so `summary()` reports the
  // label's state rather than recomputing it. "unresolved" means the label shows none of the three
  // sentences — a defect the readback should print rather than hide.
  [[nodiscard]] QString applicationWordFromLabel() const;
  // Fill the eight EFFECT | STORAGE | CARRIER rows for the current target profile and kind.
  void rebuildDestTable();
  void updateApplicationLine();

  Theme theme_;
  // The shell's fact, kept so the readback can print the id it was given (the line itself shows a title).
  std::string outputDriverId_;
  akseq::config::InstrumentKind kind_ = akseq::config::InstrumentKind::Melodic;
  QLabel* outputDriverValue_ = nullptr;
  QComboBox* target_ = nullptr;
  QTableWidget* table_ = nullptr;
  QLabel* capabilities_ = nullptr;
  QLabel* application_ = nullptr;
};

}  // namespace akseq::ui
