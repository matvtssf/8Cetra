// InstrumentPanel — the Instruments and Samples tabs (docs/12-instrument-sample-model.md, docs/17 Q5).
//
// THE SHAPE, as of the 2026-10-18 rework:
//
//   list column (LEFT)   the instruments (or, on the Samples tab, nothing — the sample list lives in the
//                        sample view's own column)
//   detail stack (RIGHT) 1 NAME / SOURCE / GM / TYPE field block, with the EFFECT DESTINATIONS button
//                          under the TYPE switch
//                        2 KEYBOARD — the 88-key bed, above the map so the numbers it draws are the first
//                          thing read
//                        3 KEY MAP — the instrument's key-split REGIONS (melodic) or per-key DRUM RECORDS,
//                          drawn as horizontal CHANNEL STRIPS: sample chooser first, then the key fields,
//                          then VOLUME / PAN / ATTACK / SUSTAIN RATE / SUSTAIN MODE / RELEASE as knobs (the
//                          same Knob the envelope pane and the arrangement's pan pot use), REVERB as the
//                          mapping modal's on/off switch, and an ADSR ENVELOPE PREVIEW at the right that
//                          follows the highlighted strip
//                        4 SAMPLE VIEW — the waveform plus the sample list in its own column
//
// THE OLD TABLE IS GONE, at the user's request ("horizontal channel strips. Volume, Pan, ADSR settings
// should all be knobs ... Reverb should be an on off switch ... Sample column should be first ... add an
// envelope preview on the right side of the table"). The old bottom EnvelopePane is gone too: its knobs
// were read-only and the strips' knobs are the editable form of the same eight ADSR fields, with the
// preview showing the resulting curve. `envelopeSummary()` is kept as a headless readback and now reports
// the preview (the real level-generator curve, as before).
//
// THE EFFECT DESTINATIONS MOVED TO A MODAL. The capability table "looks like an informational panel ... it's
// making the instrument pane messy", so the pane keeps one button and `InstrumentDestinationsDialog` owns the
// OUTPUT/TARGET driver lines, the eight-row EFFECT/STORAGE/CARRIER table and the APPLICATION sentence.
//
// THE PANE IS READ-ONLY ABOUT THE SONG: the key map edits the in-memory model (the manifest boundary every
// other field uses), and the destination modal is a capability report from the driver registry. The running
// output driver is told to the pane by the shell (`setOutputDriverId`); it is never guessed.

#pragma once

#include "envelope_preview.h"
#include "keyboard_pane.h"
#include "sample_view_pane.h"
#include "theme.h"

#include "akseq/config/instrument_model.h"
#include "akseq/config/driver.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <QWidget>
#include <QComboBox>

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <memory>
#include <vector>

class QLabel;
class QLineEdit;
class QDoubleSpinBox;
class QListWidget;
class QToolButton;
class QVBoxLayout;

namespace akseq::ui {

class Knob;
// The instrument tab's integer field (ui/value_spin.h): a line edit whose stacked up/down buttons are
// painted in the Theme, replacing QSpinBox for the strips and the header block.
class ValueSpin;

class InstrumentPanel : public QWidget {
  Q_OBJECT

 public:
  explicit InstrumentPanel(const Theme& theme, QWidget* parent = nullptr);

  // Build the model from the bank. `sampleCount` is the bank's articulation count, which is what makes
  // the migration lossless: each name in names.json attaches to the SAMPLE at that index. THE OWNING
  // HANDLE (2026-11-15): the panel renders the bank across reloads, and every `Playback::load` replaces
  // the bank's shared_ptr and destroys the previous object — a borrowed raw pointer here read freed
  // memory on the first use after a session switch (the SMW-to-IT open crash). The handle keeps the
  // bank alive for as long as the panel describes it; the raw `bank_` view is unchanged for the body.
  void setBank(std::shared_ptr<const akseq::play::AkaoBank> bank, const akseq::config::InstrumentNames& names);
  // REPLACE THE MODEL WITH ONE THE CALLER BUILT. The shell builds this from an FF8/FF9 import's SOURCE
  // instrument set (`instrumentModelFromSourceInstruments` in shell.cpp) — the song's real key-split
  // instruments, which the synthesized bank's programs cannot describe. `setBank` stays the path for a
  // bank-derived (FF7/SNES) model. The panel owns the copy it is handed and resets the selection and the
  // unsaved marker, so both entry points leave the pane in the same consistent state.
  void setSourceModel(const akseq::config::InstrumentModel& model,
                      const QString& headingNote = QString());
  // THE DECODED SOURCE PCM for the Samples tab (GC/Wii): the model names the rows, this supplies the waveform
  // and the audition bytes. `setSourceModel` alone leaves the pane on the AkaoBank decode path, which has no
  // bank for a GC/Wii import.
  void setNativeSamples(std::vector<SampleViewPane::NativeSample> samples);
  // ONE WAV THE SHELL DECODED (2026-11-21). Adds the pane's drawing copy, a model row so the Samples list
  // shows it, and selects it. No instrument is assigned: an imported sample is a sample, not a program.
  void addImportedSample(int id, const QString& name, const SampleViewPane::NativeSample& sample);
  // WHICH DRIVER THIS BUILD PLAYS, as a fact from the shell: called on song load and on driver change.
  // It is shown in the EFFECT DESTINATIONS modal's OUTPUT DRIVER line and used as that dialog's default
  // TARGET, and `summary()` reports it. An id the registry does not know is a real state and falls back to
  // the default driver rather than inventing a title.
  void setOutputDriverId(const std::string& driverId);
  // WHICH DRIVER'S DEFINITION THE SOURCE BOX DESCRIBES. `setOutputDriverId` is the stream being written;
  // after an FF4/FF5/FF6/CT import that is FF7, while the instruments and their sources still came from the
  // source game. The shell passes its provenance id (`driverId_`) here so the Source box reads the same
  // definition the instrument list does.
  void setSourceDriverId(const std::string& driverId);
  // THE SESSION DRIVER'S OWN SOURCE NOTES. FF4/FF5/FF7 have an `instruments.json` whose `source` is the
  // VGM attribution; FF6/CT have no such file and carry the same value on `AkaoBank::articulationSources`.
  // This reads the definition for the driver the song came from and puts its sources on the model, so the
  // Source box describes the same definition the instrument list does instead of the FF7 target catalogue.
  void applyDefinitionSources();
  // THE SONG-LEVEL EFFECT'S WORD IN UPPER CASE, for the key map's REVERB/ECHO column caption and tooltip:
  // "REVERB" under a PlayStation output target and "ECHO" under a Super Famicom one (the user's rule,
  // 2026-10-19). Uppercase because the strip captions are; the shell passes it already upper-cased so a
  // Japanese session gets its own word rather than an English one passed through `toUpper`.
  void setEffectName(const QString& upperName);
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
  // THIS IS WHERE THE LAYOUT IS READ BACK. The 2026-10-18 rework is a set of claims about ARRANGEMENT (the
  // keyboard above the key map, the map drawn as strips rather than a table, an envelope preview beside it,
  // the Effect Destinations section gone from the body, the old envelope pane gone) and a build cannot show
  // any of them. The summary carries the numbers that can falsify them: the widget coordinates that give the
  // stack order, the strip count/height, the preview's presence and point count, and a search of the widget
  // tree for the removed sections' headings.
  [[nodiscard]] QString summary() const;
  // HEADLESS READBACK of the key map and the driver standard: the selected instrument's map mode and every
  // strip row (sample, keys, knobs, reverb), the envelope preview's state, then the running driver's eight
  // destination rows and the APPLICATION verdict. This is how the arrangement is verified without a
  // screenshot — a strip that stopped filling would look exactly like one with nothing to show.
  [[nodiscard]] QString instrumentMapSummary() const;
  // The envelope PREVIEW's state, so a check can confirm the curve is the real generator rather than a
  // placeholder: a drawn curve with no points would look plausible and mean nothing.
  [[nodiscard]] QString envelopeSummary() const;
  // Readback for the FM editor (visibility, operator count, and the values
  // currently shown for the selected instrument).
  [[nodiscard]] QString fmSectionSummary() const;
  // THE PER-INSTRUMENT GAIN READOUT (docs/193): the sentence shown for the selected FF4 instrument (empty for
  // every bank whose rows do not carry a measured GAIN rate), and the label update that shows/hides it. It
  // reads the bank's own `AkaoArticulation::gainRate`, so the readout and the data cannot disagree.
  [[nodiscard]] QString gainReadoutText() const;
  void updateGainReadout();
  // THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2): fill rate / depth / delay from the selected instrument's
  // articulation (and show the block only when it has one), and the check readback for gates.
  void refreshVibratoSection();
  [[nodiscard]] QString vibratoSummary() const;
  // The keyboard's own check: it hit-tests the centre of a black key and reports which key that resolved
  // to, plus the sample colours painted and where the numbers sit vertically. If drawing and hit-testing
  // ever drift, or the numbers are not bottom-aligned, these numbers are where it shows.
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
  // The kind the pane is currently showing, for a headless caller (the shell's `--shot-dialog instdest`
  // builds the destinations modal with the same profile column the pane would). A one-line accessor rather
  // than making the shell guess: the two controls describe the same instrument.
  [[nodiscard]] akseq::config::InstrumentKind currentKindForCheck() const;

  // Visual velocity meter is hidden by default; can be enabled for debugging.
  void setShowVelocityMeter(bool show);
  [[nodiscard]] bool showVelocityMeter() const;

  // Check / test helpers to simulate pressing and releasing a key on the keyboard.
  void auditionKeyPressForCheck(int key, int velocity = 100);
  void auditionKeyReleaseForCheck(int key);
  // docs/175 WP-I headless seam: open the Samples tab on sample `id` through the pane's own path (the same
  // one a list click takes), so a screenshot can show the PWM Pulse group, which exists only for that row.
  void selectSampleForCheck(int id);
  // THE INSTRUMENTS TAB'S HEADLESS SELECTION (docs/221): select a 0-based instrument row through the same
  // path a list click takes, so a screenshot can show that instrument's tracker envelopes.
  void selectInstrumentForCheck(int row);
  // THE LOADED SONG'S SAMPLE USE. The shell computes the articulation rows its programs actually reach and
  // hands them here; the Samples list marks those rows without changing which sample is selected for the
  // waveform.
  void setUsedSampleIds(std::vector<int> sampleIds);
  [[nodiscard]] const std::vector<int>& usedSampleIds() const noexcept { return usedSampleIds_; }
  [[nodiscard]] int usedSampleCount() const noexcept {
    return static_cast<int>(usedSampleIds_.size());
  }
  [[nodiscard]] QString sampleUsageSummary() const;
  // Which tracker envelope the section shows (0 volume, 1 panning, 2 pitch/filter), for a headless check.
  void selectEnvelopeKindForCheck(int kind);
  // The PWM pulse row is a BANK articulation with no model sample of its own, so it is selected by its
  // measured start address through the same `setArticulation` a list click reaches; the group exists only
  // while that row is showing.
  void selectPwmSampleForCheck();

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
  // The Samples tab's Import button reached this panel from the sample pane; the shell owns the model and
  // the session's sample table, so it opens the picker and adds the row.
  void sampleImportRequested();
  void pwmPulseSettingsEdited(double dutyMin, double dutyMax, double lfoHz, double updateHz);
  // Per-instrument or per-region tuning edited in the panel (coarse semitones, fine cents).
  void instrumentTuningEdited(int program, int sampleId, int coarseSemitones, int fineCents);
  // THE INSTRUMENT'S OWN VIBRATO OSCILLATOR (docs/246 §246.2): the Rare compact-sequence families (GoldenEye,
  // Banjo-Kazooie/Tooie, DK64) state the LFO on the bank INSTRUMENT - rate Hz, depth cents peak-to-peak and a
  // per-note delay seconds - not as a track command. This is the editable form of that setting: the shell
  // writes the three values onto the articulation and reloads, the way an instrument tuning edit does.
  void instrumentVibratoEdited(int program, int sampleId, double rateHz, double depthCents, double delaySeconds);
  void fmToSamplesRequested();

 private:
  void rebuildList();
  // WHETHER THE LOADED BANK SUPPLIES THE INSTRUMENT NAMES. True for the bank an FF4 import builds (it
  // carries a name per articulation) and false for a bank read out of a PSF, whose names live in the FF7
  // catalogue - so this is the one question that decides whose names the instrument list and the Name field
  // show, and it is asked in one place.
  [[nodiscard]] bool bankCarriesNames() const;
  // WHETHER THE LOADED BANK DECLARES ITS OWN INSTRUMENT GROUPING (`AkaoBank::instrumentLayout`): one
  // instrument owning many key regions, as FFX's WD bank does. When it does, THAT is the instrument list -
  // one row per source instrument, not one per program the `programMap` walk reaches - and the row names
  // come from the model's instruments (the names the importer read) rather than from the articulation at
  // the row's program. False for every PSF bank and cartridge build, which is why nothing else changes.
  [[nodiscard]] bool bankDeclaresInstrumentGroups() const;
  // THE PROGRAMS THE INSTRUMENT LIST SHOWS, in order: the bank's own when it carries names (one per program
  // its `programMap` selects - the FF4 sample ids an imported song's ProgramChange carries), otherwise every
  // program the model records. ONE derivation, because the rows and the "(n)" in the heading are the same
  // claim and drifted apart the moment they were computed twice.
  [[nodiscard]] std::vector<int> listedPrograms() const;
  // THE HEADING, from the count and the scheme: one construction for `rebuildList` and `updateSummary`, which
  // both write it (the second runs on every commit) so the words cannot drift from the rows beneath them.
  [[nodiscard]] QString listHeading(int shown) const;
  void showInstrument(int program);
  void showSample(int id);
  // Make the one-sample assignments and FM patches describe the bank rows the Player will sound. Kept in
  // core (`bank_instrument_model.h`) so the shell model and this pane cannot apply two different rules.
  void syncModelToBank();
  // WHICH FIELD THE EDIT CAME FROM. A focus change emits `editingFinished` for the widget that lost focus,
  // and the old handler wrote EVERY field back: clicking Source re-committed the Name box (stale from the
  // previously selected row) onto the current instrument. Each field now commits only itself.
  enum class FieldEdit { All, Name, Source, Patch, DrumNote };
  void commitFields(FieldEdit field = FieldEdit::All);
  void updateSummary();
  // The kind switch, read and written as one thing: `kindFromWidgets` is the only reader and
  // `applyKindToWidgets` the only writer, so a click and a model load cannot leave the two disagreeing.
  [[nodiscard]] akseq::config::InstrumentKind kindFromWidgets() const;
  void applyKindToWidgets(akseq::config::InstrumentKind kind);
  // The sample list this panel shows lives in the SampleViewPane's left column, so it is rebuilt from the
  // MODEL and pushed there rather than owned here.
  void pushSampleList();
  // The one sentence a list row's tooltip carries. Shared by the list build and by a commit that changes the
  // kind, so the tooltip cannot drift from the switch it describes.
  [[nodiscard]] QString instrumentTip(const akseq::config::Instrument& instrument) const;
  // Put the HIGHLIGHTED instrument's key map onto the keyboard's keys: one range per region (or one range
  // per drum key) so the numbers and the sample colours show what each key will play. An instrument with no
  // map keeps the FF4-FF7 shape (the resolved sample over the whole keyboard).
  void pushKeyboardAssignments();
  // Everything that follows "the pane is now looking at this sample": the waveform, the keyboard, the
  // preview when no map row is highlighted. One function, so those cannot drift apart on different paths.
  void showResolvedSample(int sampleId);

  // ---- THE KEY MAP: horizontal channel strips -------------------------------------------------
  //
  // A STRIP'S CONTROLS WRITE THE MODEL DIRECTLY and never rebuild the strip list from a control's own
  // callback: rebuilding would delete the widget that emitted the change. Only a selection/kind/model change
  // (and ADD/REMOVE) rebuilds. `MapField` names the model field a control edits so one callback can serve
  // every control.
  enum class MapField : std::uint8_t {
    Sample,
    LowKey,
    HighKey,
    Key,
    RelUnity,
    CoarseTune,
    FineTune,
    Volume,
    Pan,
    Reverb,
    Attack,
    SustainRate,
    SustainMode,
    Release,
  };
  [[nodiscard]] bool tuningColumnsVisible() const;
  void updateInstrumentTuningWidgets();
  void rebuildKeyMapStrips();
  // The column captions above the strips, built with the same fixed widths the strips use so the two cannot
  // drift apart when a font or a column changes.
  void buildStripHeader(QVBoxLayout* column, akseq::config::InstrumentKind kind);
  QWidget* buildStrip(int row, akseq::config::InstrumentKind kind);
  // One value of one strip was edited: clamp it into the model, mark dirty, refresh the preview/summary.
  void onMapValueEdited(int row, MapField field, int value);
  void updateMapButtons();
  void onAddMapRow();
  void onRemoveMapRow();
  // The highlighted strip: one place sets the strip's visual state, the keyboard's assignments and the
  // envelope preview, so a click cannot leave them describing different rows.
  void selectMapRow(int row);
  void applyStripSelection();
  void updateEnvelopePreview();
  // The eight ADSR fields the highlighted row composes over its sample's articulation, or the resolved
  // sample's own fields when no row is highlighted.
  [[nodiscard]] std::array<std::uint8_t, 8> previewFields() const;
  [[nodiscard]] std::array<std::uint8_t, 8> sampleAdsrFields(int sampleId) const;
  // The instrument the list selection points at, or nullptr.
  [[nodiscard]] const akseq::config::Instrument* selectedInstrument() const;
  // The same instrument, writable: the tracker envelope editor edits the model in place (the pane owns its
  // copy; the shell reads it back for the .it export path).
  [[nodiscard]] akseq::config::Instrument* selectedInstrumentMutable();

  // ---- THE TRACKER INSTRUMENT (Impulse Tracker; docs/221) --------------------------------------
  //
  // The three 25-point envelopes (volume, panning, pitch - the pitch one can instead drive the filter) and
  // the instrument's initial cutoff/resonance (IFC/IFR). Built only for a model that carries them
  // (`Instrument::envelopes.present`), so no other format grows a section with nothing behind it.
  void buildEnvelopeSection(QWidget* details);
  void refreshEnvelopeSection();
  // THE YM2612 FM INSTRUMENT EDITOR: all four operators' register fields and
  // the shared algorithm / feedback / LFO fields, visible for a Genesis-family
  // instrument (or when the running output target is one of the Genesis rows).
  void buildFmSection(QWidget* details);
  void refreshFmSection();
  void onFmFieldEdited(int operatorIndex, int fieldIndex, int value);
  void onEnvelopePointAdded(int tick, int value);
  void onEnvelopePointMoved(int index, int tick, int value);
  void onEnvelopePointRemoved(int index);
  [[nodiscard]] akseq::config::TrackerEnvelope* currentTrackerEnvelope();
  void markEnvelopeEdited();
  // NEW NOTE ACTION / DCT / DCA, written to the selected instrument and exported with it (IT only).
  void markNnaEdited();
  void retranslateNnaCombos();
  [[nodiscard]] QString trackerEnvelopeSummary() const;
  [[nodiscard]] akseq::config::InstrumentKind currentKind() const;
  // THE SEQUENCER'S SAMPLE COLOURS, indexed exactly like the piano roll's note colours
  // (`Theme::instrumentColour` = the core's own `trackColour` table): a key's sample number and its colour
  // band are drawn in the colour of the sample that serves it.
  [[nodiscard]] QColor sampleColourForId(int sampleId) const;
  // The running driver (the shell's fact) and its capability profile; never inferred from the song.
  [[nodiscard]] QString runningDriverId() const;
  [[nodiscard]] const akseq::config::DriverInstrumentProfile& runningProfile() const;
  // The APPLICATION verdict for the RUNNING driver, from the output-writer registry: "native" when every
  // destination row is instrument data, "encoded" when a writable output writer exists, "playbackOnly" for
  // a read-only output writer, and "noEncoder" otherwise. The modal states the same rule for a selectable
  // target (config::instrumentEffectApplication).
  [[nodiscard]] QString applicationName() const;
  // Open the EFFECT DESTINATIONS modal for the currently selected kind.
  void openDestinationsDialog();
  // false = whole bank; true = the selected instrument.  The panel owns the edited model and the decoded
  // bank handle, so it opens the export modal and hands both to the core instrument writer.
  void openInstrumentExportDialog(bool individual);

  Theme theme_ = Theme::dark();
  akseq::config::InstrumentModel model_;
  int tab_ = 0;
  bool dirty_ = false;
  bool loading_ = false;  // guards the field signals while the widgets are being populated

  QListWidget* list_ = nullptr;
  QLineEdit* name_ = nullptr;
  QLineEdit* source_ = nullptr;
  ValueSpin* gmPatch_ = nullptr;
  // THE KIT PIECE, which is a NOTE and therefore has its own field: 35 is a kick as a note and
  // Fretless Bass as a program, so the two cannot share a control. Only enabled while the switch says
  // DRUM, because a melodic instrument has no kit piece to name.
  ValueSpin* gmDrumNote_ = nullptr;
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
  // The field block: Name/Source/GM on the LEFT, the Type switch + destinations button on the RIGHT.
  QWidget* form_ = nullptr;
  QWidget* tuningBlock_ = nullptr;
  QLabel* coarseKnobLabel_ = nullptr;
  QLabel* fineKnobLabel_ = nullptr;
  Knob* coarseKnob_ = nullptr;
  Knob* fineKnob_ = nullptr;
  QWidget* typeBlock_ = nullptr;
  QLabel* nameLabel_ = nullptr;
  QLabel* sourceLabel_ = nullptr;
  // THE PER-INSTRUMENT GAIN READOUT (docs/193). FF4's GAIN decay rate is a FIXED property of each instrument
  // in the game's sound bank (docs/45 §3; the loader that initialises the per-voice GAIN byte is unlocated,
  // docs/27 §2/§5), so this label STATES it - it is deliberately not a control. Hidden for every bank whose
  // articulations do not carry a measured rate (AkaoArticulation::gainRate == 0xFF).
  QLabel* gainReadoutLabel_ = nullptr;
  // THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2) - the same kind of header block, but a CONTROL: rate,
  // depth (cents peak-to-peak) and delay (seconds). Shown only when the selected instrument's articulation
  // carries an instrument vibrato (>0 rate or depth); hidden for every other instrument.
  QWidget* vibratoBlock_ = nullptr;
  QLabel* vibratoHeading_ = nullptr;
  QLabel* vibratoRateLabel_ = nullptr;
  QLabel* vibratoDepthLabel_ = nullptr;
  QLabel* vibratoDelayLabel_ = nullptr;
  QDoubleSpinBox* vibratoRate_ = nullptr;
  QDoubleSpinBox* vibratoDepth_ = nullptr;
  QDoubleSpinBox* vibratoDelay_ = nullptr;
  QLabel* gmLabel_ = nullptr;
  QLabel* typeLabel_ = nullptr;
  QToolButton* kindMelodic_ = nullptr;
  QToolButton* kindDrum_ = nullptr;
  QToolButton* exportButton_ = nullptr;
  QToolButton* fullBankExportButton_ = nullptr;
  QToolButton* destinationsButton_ = nullptr;
  EnvelopePreview* envelopePreview_ = nullptr;
  KeyboardPane* keyboard_ = nullptr;
  SampleViewPane* sampleView_ = nullptr;
  QWidget* detailBottomSpacer_ = nullptr;

  // ---- THE TRACKER INSTRUMENT SECTION (docs/221) ------------------------------------------------
  QWidget* envelopeSection_ = nullptr;
  QWidget* fmSection_ = nullptr;
  std::array<ValueSpin*, 44> fmOperatorFields_{};
  std::array<ValueSpin*, 6> fmGlobalFields_{};
  QLabel* trackerEnvelopeHeading_ = nullptr;
  QLabel* trackerEnvelopeHint_ = nullptr;
  class InstrumentEnvelopeCurve* trackerCurve_ = nullptr;
  QToolButton* trackerVolumeButton_ = nullptr;
  QToolButton* trackerPanButton_ = nullptr;
  QToolButton* trackerPitchButton_ = nullptr;
  QToolButton* trackerEnabledButton_ = nullptr;
  QToolButton* trackerLoopButton_ = nullptr;
  QToolButton* trackerSustainButton_ = nullptr;
  QToolButton* trackerCutoffModeButton_ = nullptr;
  QLabel* trackerFilterHeading_ = nullptr;
  ValueSpin* trackerCutoffField_ = nullptr;
  ValueSpin* trackerResonanceField_ = nullptr;
  QToolButton* trackerCutoffUseButton_ = nullptr;
  QToolButton* trackerResonanceUseButton_ = nullptr;
  QLabel* trackerFilterHint_ = nullptr;
  // NEW NOTE ACTION and the duplicate check (IT only; the whole section is shown only for a tracker model).
  QLabel* trackerNnaHeading_ = nullptr;
  QComboBox* trackerNnaCombo_ = nullptr;
  QComboBox* trackerDctCombo_ = nullptr;
  QComboBox* trackerDcaCombo_ = nullptr;
  QLabel* trackerNnaHint_ = nullptr;
  int trackerEnvelopeKind_ = 0;  // 0 = volume, 1 = panning, 2 = pitch/filter

  // ---- THE KEY MAP SECTION (FF8/FF9 regions or drum records) ------------------------------------
  QWidget* keyMapSection_ = nullptr;
  QLabel* keyMapHeading_ = nullptr;
  QLabel* keyMapKind_ = nullptr;  // REGIONS / DRUM RECORDS, following the selected instrument's kind
  QLabel* keyMapHint_ = nullptr;  // replaces the strips when there is no map; keeps the ADD button beside it
  QToolButton* mapAdd_ = nullptr;
  QToolButton* mapRemove_ = nullptr;
  // THE STRIP AREA: the column of strips on the left, the envelope preview on the right. Both are built
  // into `keyMapBody_`; `stripsLayout_` is the VBox the strips and the header row live in.
  QWidget* keyMapBody_ = nullptr;
  QWidget* stripsHost_ = nullptr;
  QWidget* stripHeader_ = nullptr;
  QVBoxLayout* stripsLayout_ = nullptr;
  std::vector<QWidget*> stripWidgets_;
  QWidget* previewColumn_ = nullptr;
  QLabel* previewHeading_ = nullptr;
  QLabel* previewCaption_ = nullptr;
  int mapSelectedRow_ = -1;
  bool mapLoading_ = false;  // guards the control signals while the strips are being populated

  // The running driver, kept as its catalogue TITLE KEY so retranslate() can re-word the button's tooltip
  // without the shell having to call setOutputDriverId again for a language switch.
  std::string runningDriverId_ = std::string(akseq::config::kDefaultDriverId);
  std::string runningDriverTitleKey_;
  // The provenance id of the loaded song's own driver (ff4/ff5/ff6/ct/ff7/...), used only to find that
  // driver's instrument definition for the Source column.
  std::string sourceDriverId_ = std::string(akseq::config::kDefaultDriverId);
  // PROGRAM -> SOURCE from the SESSION driver's own `instruments.json`. Kept apart from `model_` because
  // the shell overlays the FF7 target catalogue on that model for the mapping modal, and that overlay would
  // otherwise replace the Source box with FF7's value. Empty for FF6/CT (no instruments file); their
  // `AkaoBank::articulationSources` is the same fact.
  std::map<int, std::string> definitionSources_;
  // The same fact keyed by ARTICULATION, because a 1:1 model's program is not always the bank's articulation
  // (FF4's sample ids are 1-based, and a per-song FF6 map points programs anywhere). `showInstrument` asks
  // the bank for the articulation first, then this map.
  std::map<std::size_t, std::string> definitionArticulationSources_;
  // THE CATALOGUE'S NAME AND GM NUMBER FOR THE SAME ARTICULATION, when the catalogue is keyed by the
  // source's own sample id (`ff4.instruments.json`: ids 1..22, 100..106) rather than by program. The
  // user's report is exactly this gap: *"when I load an SPC, sample names in the instrument jsons are
  // missing from the instrument tab"* - the FILES carried "strings", "flute", "timpani" and the pane
  // showed "Sample 01".."Sample 06", because nothing on this path read `name` at all.
  std::map<std::size_t, std::string> definitionArticulationNames_;
  std::map<std::size_t, int> definitionArticulationPatches_;
  // The running driver's word for the song-level effect, upper-cased for the strip captions.
  QString effectNameUpper_ = QStringLiteral("REVERB");
  // TRUE WHEN THE MODEL CAME FROM `setSourceModel` RATHER THAN A BANK. The FF8/FF9 import's synthesized
  // bank carries articulationNames, so `bankCarriesNames()` would otherwise make the list describe the
  // BANK's programs instead of the source model's instruments. Samples' names may still come from the
  // bank — only the list and the instrument records are the model's.
  bool modelOwnsList_ = false;
  // THE SCHEME THE CURRENT LIST'S NAMES COME FROM, appended to the heading ("N64 source bank"). Set by
  // `setSourceModel` when the caller's model is built from a source identity the pane cannot derive itself
  // (the N64 bank's program/drum rows); cleared by `setBank`, so a bank-derived list states nothing. The
  // heading is where the scheme belongs: a row reading "N64 program 0" must say what that number is rather
  // than look like a game instrument name (user report 2026-11-12, item 1).
  QString headingNote_;

  int soundingKeyCount_ = 0;
  // The selection, held as IDS rather than as list rows: the sample list lives in another pane now, so "the
  // row you clicked" is no longer this panel's to read. `instrumentRow_` is an index into
  // `model_.instruments` and `currentSampleId_` is a sample id.
  int instrumentRow_ = -1;
  int currentSampleId_ = -1;
  // The sample the panel RESOLVED to show. Written wherever the selection changes, so the waveform and the
  // keyboard cannot disagree with the panel about which sound is on screen.
  int panelSample_ = -1;
  // What happened when the shell handed over `instruments.json`: "(no file)", "applied" or "refused".
  QString jsonStatus_;
  // The ADSR bytes come from the bank, not from the model's Sample: they are hardware, and the model
  // deliberately carries documentation rather than hardware.
  std::shared_ptr<const akseq::play::AkaoBank> bankOwner_;  // keeps the borrowed view alive
  const akseq::play::AkaoBank* bank_ = nullptr;
  // List row -> model instrument row. For a sparse bank programMap these differ (FF6 program 32 is list row
  // 8), and selecting the list row must show that program's instrument, not model program 8.
  std::vector<int> listModelRows_;
  // Articulation rows the loaded song plays, handed over by the shell.
  std::vector<int> usedSampleIds_;
};

}  // namespace akseq::ui
