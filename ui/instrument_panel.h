// InstrumentPanel — the Instruments and Samples tabs (docs/12-instrument-sample-model.md, docs/17 Q5).
//
// THE SHAPE IS docs/19's "Instruments tab", and it was rebuilt to it after a round that contradicted the
// spec: the instrument list is the body's LEFT column, the fields (Name / Source / GM) are the first row of
// the detail stack with the TYPE switch on their RIGHT, and below them the panes are ENVELOPE, then
// KEYBOARD, then SAMPLE VIEW (which owns the sample list in its own left column). Two sections are gone
// rather than moved: "Assigned Samples" — the sample's number is on the keys and its row is highlighted in
// the sample list now — and "Sample Details", which repeated the Samples tab.
//
// The model splits two things the old shell had merged into one flat name map:
//
//   Sample     — the bank's articulation PLUS the documentation the user supplies (source, GM patch)
//   Instrument — the thing a ProgramChange selects, with its OWN name and source, and a LIST of
//                assigned sample ids (a list because FF8/FF9 need many-to-one)
//
// The panel is editable, and that is the point: `names.json` is a migration input, not the destination.
// Edits are held in the model and written through the same manifest the Win32 shell used, so an edit
// here survives a restart without ever touching the song.
//
// WHAT THIS DELIBERATELY DOES NOT DO. It does not write to the sequence. An instrument name is
// documentation ABOUT the music, not part of it — the format has nowhere to put it. Keeping that
// boundary is what makes the editor safe to use on a file you care about.
//
// THE FF8/FF9 INSTRUMENT STANDARD (docs/79, config/instrument_standard.h) added two sections between the
// field block and the sample view, because an FF8/FF9 instrument carries more than a sample id:
//
//   KEY MAP              — the instrument's key-split REGIONS (melodic) or per-key DRUM RECORDS, edited
//                          straight into the model. FF4-FF7 instruments usually have no map, and then a
//                          hint sentence replaces the grid rather than an empty table.
//   EFFECT DESTINATIONS  — where the selected TARGET driver stores each of the eight effects: its own
//                          instrument data, FF7's sequence-resident kit, a baked sequence event, or nowhere.
//                          A sentence under the table says what THIS build would do with the values for that
//                          driver; this pane never bakes anything itself (the FF8/FF9 importers own the
//                          note-to-record knowledge and the stream), so there is no bake action here.
//
// BOTH SECTIONS ARE READ-ONLY ABOUT THE SONG: the key map edits the in-memory model (the same manifest
// boundary every other field uses), and the destination table is a capability report from the driver
// registry. The output driver is told to the pane by the shell (`setOutputDriverId`); it is never guessed.

#pragma once

#include "envelope_pane.h"
#include "keyboard_pane.h"
#include "sample_view_pane.h"
#include "theme.h"

#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"
#include "akseq/codec/akao/akao_seq.h"

#include <QWidget>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

class QComboBox;
class QEvent;
class QLabel;
class QLineEdit;
class QListWidget;
class QSpinBox;
class QTableWidget;
class QToolButton;

namespace akseq::ui {

class InstrumentPanel : public QWidget {
  Q_OBJECT

 public:
  explicit InstrumentPanel(const Theme& theme, QWidget* parent = nullptr);

  // Build the model from the bank. `sampleCount` is the bank's articulation count, which is what makes
  // the migration lossless: each name in names.json attaches to the SAMPLE at that index.
  void setBank(const akseq::play::AkaoBank* bank, const akseq::config::InstrumentNames& names);
  // REPLACE THE MODEL WITH ONE THE CALLER BUILT. The shell builds this from an FF8/FF9 import's SOURCE
  // instrument set (`instrumentModelFromSourceInstruments` in shell.cpp) — the song's real key-split
  // instruments, which the synthesized bank's programs cannot describe. `setBank` stays the path for a
  // bank-derived (FF7/SNES) model. The panel owns the copy it is handed and resets the selection and the
  // unsaved marker, so both entry points leave the pane in the same consistent state.
  void setSourceModel(const akseq::config::InstrumentModel& model);
  // WHICH DRIVER THIS BUILD PLAYS, as a fact from the shell: called on song load and on driver change.
  // It sets the OUTPUT DRIVER line and the DEFAULT selection of the TARGET DRIVER picker (the picker
  // itself lists every registered driver so the user can compare their capability profiles). An id the
  // registry does not know is a real state and selects the default profile rather than inventing a row.
  void setOutputDriverId(const std::string& driverId);
  // 0 = Instruments (by program), 1 = Samples (by articulation id).
  void setTab(int tab);
  void setTheme(const Theme& theme);
  // Whether a sequence is loaded. With none, the pane shows the catalog's "no song loaded" sentence and hides
  // its body — four empty columns read as a broken pane, which is a different problem from an absent song.
  void setLoadedState(bool loaded);
  // RE-WORD EVERYTHING FROM THE CATALOG, in the current language. F2 switches the locale at run time; a pane
  // whose text was resolved once at construction would keep the old language until a restart. Each string is
  // re-resolved from the KEY it was built with, so no word is duplicated to be kept in step.
  void retranslate();

  [[nodiscard]] const akseq::config::InstrumentModel& model() const { return model_; }
  [[nodiscard]] int instrumentCount() const { return static_cast<int>(model_.instruments.size()); }
  [[nodiscard]] int sampleCount() const { return static_cast<int>(model_.samples.size()); }
  [[nodiscard]] bool dirty() const { return dirty_; }
  // Called by the shell once the model has actually reached disk, so the "unsaved" marker clears. The
  // panel cannot know when that happened — it does not write files, which is what makes it testable — and
  // a marker that never clears is worse than none, because it teaches the reader to ignore it.
  void markSaved();
  // APPLY THE INSTRUMENTS FILE over the model just built from the bank. The user's report: "Why are the GM
  // values empty? We had an LLM auto assign them all before, was that lost?" — it was not lost, it was never
  // READ: `instruments.json` beside the bank carries `gm_patch`, `gm_bank` and `is_drum` for every program and
  // nothing loaded it, so every GM field showed -1 while the answers sat on disk. The SHELL reads the file
  // (this panel does not touch the filesystem — that is what makes it testable) and hands the text over here.
  void applyInstrumentJson(const std::string& jsonText);
  // AND THE MANIFEST, WHICH IS THE HALF THAT CARRIES THE USER'S OWN EDITS. `instruments.json` is the
  // catalogue (names, patches, the drum flag); a `.manifest` is what `onExportManifest` writes when the
  // pane's fields are committed, and until this existed nothing read it back -- so an edit to a field
  // the JSON does not carry, such as the GM drum NOTE, could be exported and then lost. Applied AFTER
  // the JSON, because `parseManifest` leaves fields it does not mention untouched.
  void applyManifest(const std::string& manifestText);
  // A one-line description of what the panel is showing, for the status bar and for a headless check.
  //
  // THIS IS WHERE THE LAYOUT IS READ BACK. docs/19's five items are claims about ARRANGEMENT — a field block
  // with the Type switch on its right, the envelope at the top of the stack, the keyboard above the sample
  // view, the sample list inside the sample view, and two sections GONE — and a build cannot show any of
  // them. So the summary carries the numbers that can falsify them: the widget coordinates that give the
  // stack order, the geometry that puts the switch right of the fields, the columns of the sample view, and
  // a search of the widget tree for the two removed sections' headings.
  [[nodiscard]] QString summary() const;
  // HEADLESS READBACK of the two sections added for the FF8/FF9 instrument standard: the selected
  // instrument's map mode and every row, then the eight destination rows for the selected target driver
  // (effect, storage word, carrier) and the APPLICATION verdict. This is how the layout is verified
  // without a screenshot — a table that stopped filling would look exactly like one with nothing to show.
  [[nodiscard]] QString instrumentMapSummary() const;
  // The envelope pane's state, so a check can confirm the curve is the real generator rather than a
  // placeholder: a drawn curve with no points would look plausible and mean nothing.
  [[nodiscard]] QString envelopeSummary() const;
  // The keyboard's own check: it hit-tests the centre of a black key and reports which key that resolved
  // to. If drawing and hit-testing ever drift, this number is where it shows.
  [[nodiscard]] QString keyboardSummary() const;
  // The waveform's state: how many samples were decoded and where the loop is. A pane that drew an empty
  // graph would look the same as one whose decode produced nothing, so the count is reported.
  [[nodiscard]] QString sampleViewSummary() const;
  // Light the keys sounding on this track at this tick. The keys come from the MODEL, so the keyboard
  // agrees with the notation rather than approximating it.
  void setSoundingFromSequence(const akseq::codec::akao::Sequence* seq, int track,
                               std::int32_t tick);
  // How many keys are lit. "The keyboard highlights what is playing" is otherwise unverifiable from a
  // report, and a keyboard that lights nothing looks the same as one that is correct during a rest.
  [[nodiscard]] int soundingKeyCount() const;

  // Visual velocity meter is hidden by default; can be enabled for debugging.
  void setShowVelocityMeter(bool show);
  [[nodiscard]] bool showVelocityMeter() const;

  // Check / test helpers to simulate pressing and releasing a key on the keyboard.
  void auditionKeyPressForCheck(int key, int velocity = 100);
  void auditionKeyReleaseForCheck(int key);

 signals:
  // (The old `saveRequested()` signal was emitted on every field commit and connected nowhere. The pane's
  // edits are exported explicitly through File > Export Manifest, which reads this pane's model; the signal
  // and two comments claiming a connection existed are gone -- audit UI-06.)
  void statusMessage(const QString& text);
  void auditionRequested(int sampleId, int key, int velocity,
                         const std::array<std::uint8_t, 8>& adsr);
  void auditionStopped();
  // THE LOOP START MOVED, forwarded from the sample pane's own control. `block` is an SPU 16-byte block index
  // (PSX rules; see SampleViewPane::setLoopStartBlock for why the unit is the output mode's). The panel does
  // not own the bank -- the shell does -- so the edit is passed up rather than applied here.
  void sampleLoopStartEdited(int sampleId, int block);

 protected:
  // FOCUS ON A CELL WIDGET SELECTS ITS ROW. A QSpinBox cell widget swallows the click that would
  // otherwise select the table row, and REMOVE ROW must delete the row the user is looking at rather
  // than one that happens to be first. One event filter covers every map cell, installed as they are
  // built (and dropped with the widgets on a rebuild).
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void rebuildList();
  // WHETHER THE LOADED BANK SUPPLIES THE INSTRUMENT NAMES. True for the bank an FF4 import builds (it
  // carries a name per articulation) and false for a bank read out of a PSF, whose names live in the FF7
  // catalogue - so this is the one question that decides whose names the instrument list and the Name field
  // show, and it is asked in one place.
  [[nodiscard]] bool bankCarriesNames() const;
  // THE PROGRAMS THE INSTRUMENT LIST SHOWS, in order: the bank's own when it carries names (one per program
  // its `programMap` selects - the FF4 sample ids an imported song's ProgramChange carries), otherwise every
  // program the model records. ONE derivation, because the rows and the "(n)" in the heading are the same
  // claim and drifted apart the moment they were computed twice: the list showed 22 FF4 instruments under a
  // heading that said 128.
  [[nodiscard]] std::vector<int> listedPrograms() const;
  void showInstrument(int program);
  void showSample(int id);
  void commitFields();
  void updateSummary();
  // The kind switch, read and written as one thing: `kindFromWidgets` is the only reader and
  // `applyKindToWidgets` the only writer, so a click and a model load cannot leave the two disagreeing.
  [[nodiscard]] akseq::config::InstrumentKind kindFromWidgets() const;
  void applyKindToWidgets(akseq::config::InstrumentKind kind);
  // The sample list this panel shows lives in the SampleViewPane's left column (docs/19 item 4), so it is
  // rebuilt from the MODEL and pushed there rather than owned here.
  void pushSampleList();
  // The one sentence a list row's tooltip carries. Shared by the list build and by a commit that changes the
  // kind, so the tooltip cannot drift from the switch it describes.
  [[nodiscard]] QString instrumentTip(const akseq::config::Instrument& instrument) const;
  // Put the sample the pane has resolved onto the keyboard's keys. ONE range covering the whole keyboard for
  // FF7 (docs/19 item 4) — held as a range list so FF8/9's per-key assignment needs no new pane API.
  void pushKeyboardAssignments();
  // Everything that follows "the pane is now looking at this sample": the envelope, the waveform, the
  // keyboard's numbers. One function, so those four cannot drift apart on different paths.
  void showResolvedSample(int sampleId);

  // ---- THE FF8/FF9 INSTRUMENT STANDARD: the KEY MAP section ------------------------------------
  //
  // A table cell is a value in the MODEL, not in the widget: rebuilding the table is only ever done on
  // a selection/kind/model change, never from a cell's own edit, or the QSpinBox that emitted the change
  // would be deleted underneath itself. `onMapCellEdited` therefore only writes the model and re-reads
  // the summary.
  void rebuildKeyMapTable();
  void applyMapHeaders(akseq::config::InstrumentKind kind);
  // THE COLUMN WIDTHS ARE COMPUTED, NOT CONTENT-SIZED BY THE VIEW. A cell's QSpinBox must be at least as
  // wide as three digits plus its own buttons, and every column must be at least as wide as its header;
  // the view then stretches each cell widget to its column, so a wider header column never leaves the
  // blank strip a fixed-width widget used to leave beside it.
  void applyMapColumnWidths();
  void updateMapButtons();
  void onMapCellEdited(int row, int column, int value);
  void onAddMapRow();
  void onRemoveMapRow();
  // The map's row type: which model field a table column edits. Stored per rebuild, because the melodic
  // and drum tables have ten columns each but two of them (LOW/HIGH vs KEY, REL UNITY) are different
  // fields in the same position.
  enum class MapField : std::uint8_t {
    LowKey,
    HighKey,
    Key,
    Sample,
    RelUnity,
    Volume,
    Pan,
    Reverb,
    Attack,
    SustainRate,
    SustainMode,
    Release,
  };

  // ---- THE FF8/FF9 INSTRUMENT STANDARD: the EFFECT DESTINATIONS section ------------------------
  //
  // The table is built from `config::planInstrumentEffects` for the KIND currently shown and the profile
  // of the TARGET driver selected in the picker — the panel never decides for itself which driver is
  // running (the shell tells it) nor which storage a driver uses (the core's table does).
  void rebuildDestTable();
  void updateApplicationLine();
  void updateDriverLine();
  void selectTargetDriver(const std::string& driverId);
  [[nodiscard]] akseq::config::InstrumentKind currentKind() const;
  [[nodiscard]] const akseq::config::DriverInstrumentProfile& targetProfile() const;
  [[nodiscard]] QString targetDriverId() const;
  // The APPLICATION verdict for the selected target: "native" when every destination row is instrument
  // data, "importBake" when the conversion writes the leftovers into a stream this build encodes, and
  // "noEncoder" otherwise. One derivation, so the sentence and the readback cannot disagree.
  [[nodiscard]] QString applicationName() const;
  [[nodiscard]] QString applicationSentence() const;

  Theme theme_ = Theme::dark();
  akseq::config::InstrumentModel model_;
  int tab_ = 0;
  bool dirty_ = false;
  bool loading_ = false;  // guards the field signals while the widgets are being populated

  QListWidget* list_ = nullptr;
  QLineEdit* name_ = nullptr;
  QLineEdit* source_ = nullptr;
  QSpinBox* gmPatch_ = nullptr;
  // THE KIT PIECE, which is a NOTE and therefore has its own field: 35 is a kick as a note and
  // Fretless Bass as a program, so the two cannot share a control. Only enabled while the switch says
  // DRUM, because a melodic instrument has no kit piece to name.
  QSpinBox* gmDrumNote_ = nullptr;
  QLabel* gmDrumNoteLabel_ = nullptr;
  QLabel* heading_ = nullptr;
  // The "no song loaded" sentence, and the body it replaces. Both held so `setLoadedState` can swap them.
  QLabel* nothing_ = nullptr;
  QWidget* body_ = nullptr;
  // Whether a sequence is loaded. Governs the empty state, and the list column's visibility — which depends
  // on BOTH this and the current tab, so one function (`applyColumnVisibility`) decides it.
  bool loaded_ = true;
  void applyColumnVisibility();
  // The two columns of the body: the list (`listColumn_`, hidden on the Samples tab because the sample list
  // is inside the sample view there) and the scrolling detail stack.
  QWidget* listColumn_ = nullptr;
  // The field block: Name/Source/GM on the LEFT, the Type switch on the RIGHT (docs/19 item 1).
  QWidget* form_ = nullptr;
  QWidget* typeBlock_ = nullptr;
  QLabel* nameLabel_ = nullptr;
  QLabel* sourceLabel_ = nullptr;
  QLabel* gmLabel_ = nullptr;
  QLabel* typeLabel_ = nullptr;
  QToolButton* kindMelodic_ = nullptr;
  QToolButton* kindDrum_ = nullptr;
  EnvelopePane* envelope_ = nullptr;
  KeyboardPane* keyboard_ = nullptr;
  SampleViewPane* sampleView_ = nullptr;

  // ---- THE KEY MAP SECTION (FF8/FF9 regions or drum records) ------------------------------------
  QWidget* keyMapSection_ = nullptr;
  QLabel* keyMapHeading_ = nullptr;
  QLabel* keyMapKind_ = nullptr;  // REGIONS / DRUM RECORDS, following the selected instrument's kind
  QLabel* keyMapHint_ = nullptr;  // replaces the table when there is no map; keeps the ADD button beside it
  QToolButton* mapAdd_ = nullptr;
  QToolButton* mapRemove_ = nullptr;
  QTableWidget* mapTable_ = nullptr;
  std::array<MapField, 10> mapFields_{};  // table column -> model field, set per kind by applyMapHeaders
  int mapSelectedRow_ = -1;
  bool mapLoading_ = false;  // guards the cell signals while the table is being populated

  // ---- THE EFFECT DESTINATIONS SECTION -----------------------------------------------------------
  QWidget* destSection_ = nullptr;
  QLabel* destHeading_ = nullptr;
  QLabel* destDriverLabel_ = nullptr;
  QLabel* destDriverValue_ = nullptr;  // the RUNNING driver (the shell's fact), translated title
  QLabel* destTargetLabel_ = nullptr;
  QComboBox* destTarget_ = nullptr;  // every registered driver; the table describes the selected one
  QTableWidget* destTable_ = nullptr;
  QLabel* destApplication_ = nullptr;  // one localized sentence: native / importBake / noEncoder
  // The running driver, kept as its catalogue TITLE KEY so retranslate() can re-word the OUTPUT DRIVER
  // line without the shell having to call setOutputDriverId again for a language switch.
  std::string runningDriverTitleKey_;
  // TRUE WHEN THE MODEL CAME FROM `setSourceModel` RATHER THAN A BANK. The FF8/FF9 import's synthesized
  // bank carries articulationNames, so `bankCarriesNames()` would otherwise make the list describe the
  // BANK's programs instead of the source model's instruments. Samples' names may still come from the
  // bank — only the list and the instrument records are the model's.
  bool modelOwnsList_ = false;

  int soundingKeyCount_ = 0;
  // The selection, held as IDS rather than as list rows: the sample list lives in another pane now, so "the
  // row you clicked" is no longer this panel's to read. `instrumentRow_` is an index into
  // `model_.instruments` (row == program, which `modelFromBank` guarantees) and `currentSampleId_` is a
  // sample id — using one as the other was the bug waiting in the old `sampleById(row)`.
  int instrumentRow_ = -1;
  int currentSampleId_ = -1;
  // The sample the panel RESOLVED to show. Written wherever the selection changes, so the waveform and the
  // keyboard cannot disagree with the panel about which sound is on screen — the Win32 shell needed an
  // explicit note about this, because the panel is showing an instrument while the sound belongs to a
  // sample and those are different things by design.
  int panelSample_ = -1;
  // What happened when the shell handed over `instruments.json`: "(no file)", "applied" or "refused". It is
  // reported rather than shown, because the catalog has no sentence for a refused instruments file — a gap
  // worth naming rather than papering over with an English literal.
  QString jsonStatus_;
  // Kept for the envelope pane: it shows the articulation's OWN ADSR bytes, and the model's Sample
  // does not carry them — they belong to the bank, not to the documentation.
  const akseq::play::AkaoBank* bank_ = nullptr;
};

}  // namespace akseq::ui
