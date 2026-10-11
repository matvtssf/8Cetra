// The Insert menu's two modals: a tempo change and a time-signature change (docs/17 §17.9.41).
//
// WHY THESE ARE MODALS. A tempo or metre change is inserted at a POSITION, and the position is a fact about
// the song rather than a control on a pane — the user asked for "an 'Insert' menu option at the top where the
// user can insert a tempo change and a time signature change. Both will open up a modal." A modal also makes
// the OK/Cancel pair meaningful: an edit that cannot be cancelled is not an edit, it is a change.
//
// WHAT THEY DO NOT DO. `setTempo` and `setTimeSignature` REWRITE the sequence's existing event in place and
// refuse when there is none, because adding an event changes the sequence's length and every offset. These
// dialogs INSERT one instead, through `insertControlEventBytes`, which is timeline-safe for a different reason:
// only note, tie and rest bytes advance the tick, so a control event carries no timing and inserting one moves
// no music. Both facts are load-bearing and neither is obvious, so both are stated where they are used.
//
// NO TEMPO SLIDING. The user: "We will probably add tempo sliding support later, do not add it now but note it
// that it could come eventually." Noted here rather than half-built: opcode 0xE9 TempoFade exists in the decoder
// with three operand bytes, which is where a slide would go, and nothing in this file writes it.

#pragma once

#include "theme.h"

#include "akseq/codec/akao/akao_seq.h"

#include <QDialog>

#include <cstddef>
#include <string>

class QLabel;
class QLineEdit;
class QSpinBox;

namespace akseq::ui {

// WHERE a change goes, as a musical position. Measure and beat are 1-based because that is what a musician
// reads off the ruler; the tick offset within the beat is 0-based because a beat's first tick is tick zero of
// that beat. Keeping the two conventions apart in the struct is deliberate — mixing them is how an insert
// lands one beat late.
struct InsertPosition {
  int measure = 1;  // 1-based
  int beat = 1;     // 1-based
  int tick = 0;     // 0-based offset within the beat

  // "MM:BB:TTT", the form the user asked the single position field to take: "Can we make them one field and we
  // follow the MM:BB:TTT schema?" Zero-padded the way the transport's own readout is, so the two match.
  [[nodiscard]] QString toString() const;
  // Parse the same form. A malformed value is REFUSED rather than guessed at, because a position is what the
  // edit is anchored to and a silently-corrected one would put the change somewhere the user did not ask for.
  [[nodiscard]] static bool parse(const QString& text, InsertPosition* out);
};

// Turn a musical position into a tick, using the sequence's own metre. A free function because it is a pure
// conversion over values and both dialogs need it.
//
// `ticksPerBeat` is the sequence's, not an assumed 4/4: a 3/4 song's bar is 3 beats long and using 4 would put
// every insert a beat late from bar 2 onward.
[[nodiscard]] int tickForPosition(const InsertPosition& position, int ticksPerBeat, int beatsPerMeasure);

// ---------------------------------------------------------------------------------------------
// The insertions themselves, in the core's terms
// ---------------------------------------------------------------------------------------------
//
// WHY THEY ARE HERE AND NOT IN THE DIALOG. A dialog asks for values; writing them into a sequence is a model
// edit that has to be undoable and has to report what it shifted. Keeping the two apart means the dialogs stay
// testable without a song and the edits stay callable without a dialog — which is what the headless check uses.
//
// ONE TRACK, and it is the CONDUCTOR (track 0). A tempo or metre event on every track would be several
// statements of one fact, and the Player reads the first track's; writing to all of them is how two tracks
// come to disagree about the tempo.
struct InsertOutcome {
  bool ok = false;
  std::string detail;   // the core's message on failure
  int tick = 0;         // where it landed
  std::size_t eventIndex = 0;
  std::string label;    // for the undo stack and the status line
};

// Insert a 0xE8 Tempo event at `tick`. Refuses when no track exists or when the sequence's size field is full.
[[nodiscard]] InsertOutcome insertTempoEvent(akseq::codec::akao::Sequence& seq, int tick, double bpm);

// Insert a 0xFD TimeSignature event at `tick`, operands (ticksPerBeat, numerator) — the order `setTimeSignature`
// reads them in, which is the order the encoder writes.
[[nodiscard]] InsertOutcome insertMeterEvent(akseq::codec::akao::Sequence& seq, int tick, int numerator,
                                             int denominator, int ppqn);

class InsertTempoDialog : public QDialog {
  Q_OBJECT

 public:
  // `seed` is where the field STARTS, and it is the current playback position — the user: "you did not set the
  // default position of the tempo change to be where the position is like I asked it to be." Inserting a change
  // at the playhead is the common case, so the dialog opens on it rather than on bar 1.
  //
  // `ticksPerBeat`/`beatsPerMeasure` convert the typed position into a tick; the metre is needed here rather
  // than assumed. `currentBpm` is the default tempo, because inserting a tempo change is usually a nudge from
  // what the song already does.
  InsertTempoDialog(const Theme& theme, int ticksPerBeat, int beatsPerMeasure, double currentBpm,
                    const InsertPosition& seed, QWidget* parent = nullptr);

  [[nodiscard]] InsertPosition position() const;
  [[nodiscard]] double bpm() const;
  // One line for `--report` and the headless check: what this dialog would insert.
  [[nodiscard]] QString summary() const;

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  Theme theme_;
  int ticksPerBeat_ = 48;
  int beatsPerMeasure_ = 4;
  // ONE FIELD, "MM:BB:TTT" — the user: "Tempo Change modal: Measure Beat and Tick shouldn't be 3 different
  // fields. Can we make them one field and we follow the MM:BB:TTT schema?"
  QLineEdit* at_ = nullptr;
  QSpinBox* bpm_ = nullptr;
  InsertPosition seed_;
};

class InsertMeterDialog : public QDialog {
  Q_OBJECT

 public:
  InsertMeterDialog(const Theme& theme, int ticksPerBeat, int beatsPerMeasure, int numerator, int denominator,
                    const InsertPosition& seed, QWidget* parent = nullptr);

  [[nodiscard]] InsertPosition position() const;
  [[nodiscard]] int numerator() const;
  [[nodiscard]] int denominator() const;
  [[nodiscard]] QString summary() const;

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  Theme theme_;
  int ticksPerBeat_ = 48;
  int beatsPerMeasure_ = 4;
  // MEASURE ONLY. The user: "I really do not think we need a 'Beat' or 'Tick' field for changing the time
  // signature considering they would only change at the start of a measure anyway."
  QLineEdit* measure_ = nullptr;
  QSpinBox* numerator_ = nullptr;
  QSpinBox* denominator_ = nullptr;
};

}  // namespace akseq::ui
