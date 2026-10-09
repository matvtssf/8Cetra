// The Qt shell — docs/17-qt-migration-plan.md phases Q1/Q2.
//
// This replaces the single 2,290-line drawApp() of the Win32 shell with a widget tree. The point of
// the change is structural, not cosmetic: in the Win32 version every control's rectangle was computed
// inside the paint, stashed in an AppState field, and hit-tested later by hand — which is why the
// ribbon readouts could collide with the right-anchored reverb button on a narrow window and why the
// status bar and HUD bar painted over each other. Here each region is a widget and Qt's layouts own
// the geometry, so two regions cannot overlap by construction.

#pragma once

#include "arrangement_view.h"
#include "effect_lanes_view.h"
#include "instrument_panel.h"
#include "insert_dialogs.h"  // `InsertPosition`, shared by the Insert handlers and the dialogs
#include "mml_view.h"
#include "song_panel.h"
#include "piano_roll_view.h"
#include "playback.h"
#include "theme.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/config/instrument_model.h"
#include "akseq/config/instrument_names.h"
#include "akseq/edit/undo.h"
#include "akseq/loc/loc.h"  // akseq::loc::Locale — the run-time language switch's parameter type

#include <QMainWindow>

#include <cstdint>
#include <filesystem>
#include <array>
#include <functional>
#include <map>
#include <utility>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QToolButton;
class QMainWindow;
class QAction;
class QKeyEvent;
class QMouseEvent;
class QTimer;

namespace akseq::ui {

// WHERE THE SETTINGS FILE LIVES, in the order it should be looked for. Exposed because `main()` has to read the
// persisted language BEFORE it constructs the window: every label in the window is resolved at construction, so
// a language loaded afterwards is a language the first frame ignores. The shell owns the path list (it is the
// same list the remembered song folder comes from), and `main` asks for it rather than keeping a second copy.
[[nodiscard]] std::vector<std::filesystem::path> settingsCandidatesForStartup();

// The title strip + transport ribbon (Win32 drawApp lines 5039-5256). Every field the ribbon shows
// is kept, including the ones that were easy to miss: the editable tempo, the meter from the
// sequence's own 0xFD, the loop state, the snap mode, and the selected track's instrument.
class TransportBar : public QWidget {
  Q_OBJECT

 public:
  explicit TransportBar(const Theme& theme, QWidget* parent = nullptr);

  void setPlaying(bool playing);
  void setLoaded(bool loaded);
  void setTitle(const QString& title);
  void setPosition(double seconds, double totalSeconds, long long tick, long long lastTick);
  void setTempo(double bpm);
  void setMeter(const QString& meter);
  void setLoopState(bool hasLoop, bool looping);
  // The loop region, in TICKS from the same loop the Player repeats, so the band on the progress bar and the
  // audio cannot describe different regions.
  void setLoopRangeTicks(long long startTick, long long endTick, long long lastTick);
  // The sequence's metre, so the bar/beat readout is computed rather than assumed to be 4/4.
  void setMeterInfo(int ticksPerBeat, int numerator);
  // WHICH OF THE 24 HARDWARE CHANNELS ARE SOUNDING, one bit per SPU voice. The transport forwards it to the
  // visualizer; the mask comes from the Player's render, so it reports the VOICES rather than the tracks.
  void setSoundingVoices(std::uint32_t mask);
  // The same, with each voice's envelope level, so the meters show loudness rather than only on/off.
  void setSoundingLevels(std::uint32_t mask, const std::uint16_t* levels, int count);
  // How many meters show a non-zero level. soundingChannelCount counts LIT channels; the two disagreeing is
  // exactly how a stale feed looks, so both are reported.
  [[nodiscard]] int movingChannelCount() const;
  // The ARAM budget, forwarded to the pane. MainWindow computes it because it owns the sequence and the bank.
  void setAramUsage(long long usedBytes, long long limitBytes, long long bankBytes, long long opcodeBytes,
                     long long echoBytes, const QString& driverName);
  // How many of the 24 channels are lit. Exposed so --report can show it without indChild, which needs a
  // Q_OBJECT the strip does not have.
  [[nodiscard]] int soundingChannelCount() const;
  // The channel strip's geometry, so --report can show whether it fits the window instead of relying on a
  // screenshot to reveal an overflow. A strip that runs past the right edge is clipped silently.
  // A pane's rectangle in WINDOW coordinates, by object name, so the report can prove a pane fits.
  [[nodiscard]] QRect paneRect(const QString& objectName) const;
  [[nodiscard]] QPoint channelStripTopLeft() const;
  // Whether the tempo field currently holds focus — i.e. whether a caret is blinking in it — and its focus
  // policy. Reported because a blinking caret cannot be caught reliably by a screenshot.
  [[nodiscard]] bool tempoFieldFocused() const;
  [[nodiscard]] int tempoFieldFocusPolicy() const;
  [[nodiscard]] int channelStripColumns() const;
  // Tell the meter pane how many columns to lay out. Called from MainWindow::resizeEvent, because the
  // window's width is the only non-circular measurement available.
  void setChannelColumns(int columns);
  [[nodiscard]] int channelStripWidth() const;
  [[nodiscard]] int channelStripHeight() const;
  void setSnapMode(int mode);  // 0 off, 1 beat, 2 measure
  void setInstrument(const QString& text, bool named);
  // Whether a sequence is loaded. The transport shows dead controls as dead rather than offering a Play that
  // cannot play, which is the same rule the rail follows for its tabs.
  void setHasSong(bool loaded);
  // Whether a marker is set, so the Stop button can say where it will return to. A disabled Stop on a fresh
  // song with no marker is the honest readout: there is nowhere to go back to yet.
  void setMarker(bool set);
  // RE-RESOLVE EVERY WORD THIS BAR OWNS, from the state it already holds (docs/21). Every tooltip here was
  // resolved once in the constructor, so a runtime language switch left the ribbon's tooltips in the language
  // the window was created with while the menus beside them changed.
  void retranslate();

 signals:
  void playPauseRequested();
  void stopRequested();
  // REWIND IS ITS OWN VERB, not "stop and then something else". Stop silences and returns to where playback
  // last started; this returns to the top of the song WITHOUT touching play state, so it is usable mid-play,
  // which is what a transport rewind means.
  void rewindRequested();
  // Loop and Snap are toggles the user drives from the transport, so they are signals like the rest rather
  // than the transport reaching into playback or the notation itself.
  void loopRequested();
  void reverbToggled();
  void snapRequested();
  void tempoCommitted(const QString& text);
  // A click or drag on the progress bar, as a fraction of the whole song. The widget knows pixels and not
  // ticks; the shell turns it into a position, which is where the tempo map is.
  void seekRequested(double fraction);
  // THE FILE PANE'S FOUR BUTTONS. Signals rather than the pane reaching into MainWindow: the pane owns its layout
  // and the shell owns the operations, and these are the same four requests the File menu triggers — so there is
  // one implementation per operation rather than one per entry point.
  void fileNewRequested();
  void fileOpenRequested();
  void fileSaveRequested();
  void fileExportRequested();

 protected:
  // The snap readout is a control, not a label: the Win32 ribbon cycled it on `N`, and a readout
  // that reports a mode the user cannot change from where it is shown is a half-built control.
  void mousePressEvent(QMouseEvent* event) override;

 private:
  Theme theme_;
  QLabel* title_ = nullptr;
  QToolButton* play_ = nullptr;
  QToolButton* stop_ = nullptr;
  // Rewind to the START of the song. A transport without it makes the user drag the playhead back by hand,
  // and Stop (which returns to where playback began) is deliberately not the same control.
  QToolButton* rewind_ = nullptr;
  // Where playback last STARTED. Stop returns here rather than to zero, so a stop after working on bar 40
  // does not throw the user back to the top — the shell sets it and the transport only reports whether a
  // marker is set, so the transport never has to know what a tick is.
  bool markerSet_ = false;
  bool hasSong_ = false;
  QLabel* position_ = nullptr;
  QLabel* tick_ = nullptr;
  // THE BIG READOUT: "{bar}.{beat}" largest, with the elapsed time under it. Bars are computed from the
  // sequence's own meter, set through the same `SongFacts` the Song panel shows rather than recomputed.
  QLabel* bars_ = nullptr;
  // Loop and Snap are CHECKABLE ICON BUTTONS, not labels: both are modes the user changes, and the Win32
  // ribbon let them be changed from where they were shown.
  QToolButton* loopButton_ = nullptr;
  QToolButton* snapButton_ = nullptr;
  // The progress bar. Painted, because it also shows the loop region and a QProgressBar cannot carry a Theme
  // colour without a stylesheet full of literals.
  class TransportProgress* progress_ = nullptr;
  // THE CHANNEL VISUALIZER, to the right of the transport. 24 indicators, lit from the Player's VOICE mask —
  // see `setSoundingVoices`. A class defined in shell.cpp, hence the pointer.
  class SpuChannelStrip* channels_ = nullptr;
  // THE AUDIO RAM PANE, across the top of the ribbon. A class defined in its own header.
  class AramPane* aramPane_ = nullptr;
  // THE FILE PANE, leftmost in the banner. A class defined in shell.cpp, hence the pointer.
  class FilePane* filePane_ = nullptr;
  QLineEdit* tempo_ = nullptr;
  // THE METRE FIELD IS EDITABLE. It was a QLabel whose click cycled the metre, which is not an edit — the user
  // asked for a field that shows the signature at this point in the song and can be changed. It edits the
  // sequence's existing signature IN PLACE; inserting a change mid-song is the Insert menu's job.
  QLineEdit* meter_ = nullptr;
  QLabel* instrument_ = nullptr;
  QPushButton* reverb_ = nullptr;
  // Bars/beats per measure, from the sequence's meter, so the bar readout needs no core call per frame.
  int ticksPerBeat_ = 0;
  int numerator_ = 4;
  // The loop region as fractions of the song, for the progress bar's band. Kept here rather than passed on
  // every position update because the loop changes far less often than the playhead moves.
  double loopStartSeconds_ = 0.0;
  double loopEndSeconds_ = 0.0;
  bool hasLoop_ = false;
  int snapMode_ = 0;
  // THE LAST POSITION AND PLAY STATE, kept ONLY so `retranslate` can re-word the readouts that carry a word
  // rather than a number — the tick sentence is `tick {tick} / {last}`, so a language switch has to re-send the
  // same numbers through the same sentence to change the word (docs/21). `playing_` decides which of the two
  // play/pause tooltips applies, which is otherwise only knowable from the button's icon.
  bool playing_ = false;
  double lastSeconds_ = 0.0;
  double lastTotalSeconds_ = 0.0;
  long long lastTickValue_ = 0;
  long long lastTickMax_ = 0;
  // The last voice mask this transport was given. Kept because the strip repaints only on a CHANGE, so it
  // cannot be read back as a live value — see soundingChannelCount.
  std::uint32_t channelMask_ = 0;
};
// The shell. Phase Q1 lays out every top-level region the Win32 app has; later phases fill them in.
class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  explicit MainWindow(QWidget* parent = nullptr);

  // Opens a .minipsf through the same three core calls the Win32 shell uses.
  bool openSong(const QString& path, QString* error);

  [[nodiscard]] bool hasSong() const { return !seq_.tracks.empty(); }
  // THE TRANSPORT'S FOUR VERBS, each defined once. The buttons and the keys both call these, which is the
  // only way `Space` and the Play button can be guaranteed to do the same thing — the previous version had
  // the play/pause logic copied into the button handler and again into `keyPressEvent`, and the two had
  // already drifted (Space paused, the button did not).
  void transportPlayPause();
  void transportPlayStop();
  void transportStop();
  void transportRewind();
  [[nodiscard]] double lastPaintMs() const;
  [[nodiscard]] int lastNotesPainted() const;
  [[nodiscard]] bool cacheWasReused() const;

  // Point the sidebar at a folder of songs and fill the list. Used by --folder and by the folder
  // picker; a bare launch takes the remembered folder from settings instead.
  void setSongFolder(const std::filesystem::path& folder);

  // A printable dump of the region geometry, for diagnosing layout without reading a screenshot.
  [[nodiscard]] std::vector<std::string> geometryReport() const;
  // The transport's own state: position, tempo, loop and the audio device's status. Printed rather
  // than eyeballed, so "is it actually playing" is a fact and not a look at a playhead.
  [[nodiscard]] std::vector<std::string> transportReport() const;
  // Starts playback as if the play button had been pressed, for a headless check.
  void startPlaybackForCheck();
  // Select a track as if its arrangement row had been clicked, for a headless check. Goes through the
  // same signal path the click does, so it cannot leave the panes in a state a click could not.
  void selectTrackForCheck(int track);
  // Select a rail tab as if its icon had been clicked, for a headless check.
  void selectRailForCheck(int index);

  // ---- THE FF4 IMPORT, DRIVABLE WITHOUT A MOUSE ------------------------------------------------
  //
  // WHY THIS EXISTS. The SNES import is reachable only through two file dialogs and a mapping modal
  // that exec()s, so no script could ever exercise it: the core reached 190,402 checks while the
  // application path that calls it was tested by nothing. That gap is exactly where the two real
  // defects of the previous round lived - the patch map arriving empty, and the Replace Soundbank flag
  // being read and discarded. A path that cannot be driven cannot be verified, so it is now drivable.
  //
  // Open a ROM and populate the song list, as choosing "ROM" in the Open dialog does.
  bool openSnesRomForCheck(const std::filesystem::path& romPath, QString* error);
  // Decode and load one song from the open ROM. With `autoMap` true the mapping modal is SKIPPED and the
  // scorer's own suggestions are used instead - which is both what a script needs and a useful
  // behaviour in its own right ("stop asking, use your best guess"). With it false this behaves exactly
  // as a click on the song row does, modal and all.
  bool openSnesSongForCheck(int songIndex, bool autoMap, QString* error, bool replaceBank = false);
  // How many songs the open ROM offers, and a printable account of the last import: the song, its shape,
  // and the instrument mapping the scorer chose with the name and reason behind each row. Printed rather
  // than inferred from an image, because "which sample did it pick, and why" is the whole question the
  // mapping feature exists to answer.
  [[nodiscard]] std::size_t snesSongCount() const { return snesSongs_.size(); }
  [[nodiscard]] std::vector<std::string> snesImportReport() const;
  // SHOW A DIALOG SO IT CAN BE PHOTOGRAPHED, and return it. A modal reachable only through a menu cannot
  // be inspected, and "verify visual work by looking at it" is a project rule (AGENTS.md 4) - a rule that
  // cannot be followed for dialogs is not a rule. The caller show()s this rather than exec()s it so the
  // screenshot timer still runs, grabs the window, then deletes it.
  //
  // `which` names the dialog ("open", "tempo", "meter") so the caller need not know their constructors.
  QWidget* dialogForCheck(const QString& which);
  // Create a new song from a driver and a track count, as the New Song dialog would. Separate from the
  // dialog so a headless check can exercise the real creation path without a modal.
  void newSong(const QString& driverId, int trackCount);
  [[nodiscard]] QString newSongSummary() const;
  // Walk every rail tab and assert what must stay visible and what must swap. The sidebar disappearing
  // when a tab changed was a real report, and a visibility invariant is checkable without a screenshot.
  [[nodiscard]] std::vector<std::string> uiSelfTest();
  // Dump the MML span distribution: how many spans per track, and the maximum tick any of them covers.
  // A long-running question is whether the span ranges tile each track cleanly, and the answer is a
  // histogram rather than an argument.
  [[nodiscard]] std::vector<std::string> mmlSpanReport() const;
  // Proves the MML pane's click mapping without a mouse: a document position must resolve to a tick or to a
  // `#track` header. A click that seeks to the wrong tick is otherwise invisible until someone hears it.
  [[nodiscard]] std::vector<std::string> mmlClickReport() const;
  // Drives play → pause → stop against the real transport and asserts what each must do. The user reported
  // "stop replays the song, pause doesn't work", and BOTH were true: pause wrote a flag nothing read, so it
  // stopped nothing. This is the check that would have caught it.
  [[nodiscard]] std::vector<std::string> transportSelfTest();  // The resolved text of the fixed UI strings, so "the UI is localized" is checkable. A string that shows
  // its own key is a call that did not reach the catalog.
  [[nodiscard]] std::vector<std::string> uiStringsReport() const;
  // Exercises delete → undo → redo → transpose in-process and returns a pass/fail transcript. An edit
  // path that silently does nothing is indistinguishable from one that works if the only test is a
  // click, and undo/redo are exactly where "looks fine" and "is correct" part company.
  [[nodiscard]] std::vector<std::string> editSelfTest();
  void seekTo(std::int32_t tick);

  // --- editing (Q4) -------------------------------------------------------------------------
  // Every one of these goes through the core's own edit API and then through `applyModelChange`,
  // which is the single place that rebuilds the Player and re-commits the undo stack. That is what
  // stops one edit path from losing the undo record or the playback position while another keeps it.
  void deleteSelectedNote();
  void insertNoteAtSelection();
  void transposeSelection(int semitones, bool wholeSong);
  void undoEdit();
  void redoEdit();
  void applyModelChange(const char* label);
  void refreshEditActions();
  // The import/export operations behind the HUD buttons. Each is one call into `io_dialogs`, which owns
  // the file dialog and the core invocation; these only decide what to pass and what to report.
  void onImportMidi();
  void onExportMidiSf2();
  // The modal supplies the render length and the fade; the File menu's own WAV entry passes the song's length
  // and no fade, which is what it did before the dialog existed.
  void onExportWav(double lengthSeconds = 0.0, double fadeSeconds = 0.0);
  void onExportPsf();
  void onExportManifest();
  // Where the instrument manifest belongs: `instruments.json` beside the song, or empty when the song has
  // no path yet — matching where the Win32 shell put it (app/main.cpp:1294).
  [[nodiscard]] QString instrumentManifestPath() const;
  // The frameless window's title strip. `QWidget::setWindowTitle` is NOT virtual, so there is no override to
  // hang this on; every caller goes through this helper instead, which sets both the OS title (the task
  // switcher still reads it) and the visible strip (the only place the window names itself on screen).
  //
  // Held as a plain QWidget because `DragBar` is defined in shell.cpp's ANONYMOUS namespace: forward-declaring
  // it inside `akseq::ui` made the name ambiguous and `shell.cpp` then saw two different types called
  // DragBar (error C2872). The shell only ever calls the one method it needs, through a small interface
  // rather than the concrete type.
  QWidget* dragBar_ = nullptr;
  // The strip's OWN menu bar. Not `QMainWindow::menuBar()`: `setMenuWidget` re-parents the real menu bar to
  // the window and manages it itself, which leaves a layout that cannot size it. This one is a plain child of
  // the strip, so the strip's layout owns it.
  class QMenuBar* menuBarForStrip_ = nullptr;
  // The top strip's height, in the header because the menu-bar event filter uses it.
  static constexpr int kTopStripHeight = 24;
  // Makes the menu bar's EMPTY area a drag handle. The menus themselves must still open on a click, so the
  // filter starts a move only where no menu action's rectangle contains the press.
  bool eventFilter(QObject* watched, QEvent* event) override;
  // `DragBar::setTitle` in one callable, so the concrete type does not have to be visible from this header.
  std::function<void(const QString&)> dragBarSetTitle_;
  // `DragBar::retranslate`, for the same reason: the title-bar's minimise/maximise/close tooltips are words
  // this shell must be able to re-resolve after a language change, and the class that owns them lives in
  // shell.cpp's anonymous namespace (docs/21).
  std::function<void()> dragBarRetranslate_;
  void applyWindowTitle(const QString& title);
  void onModulation();
  // The Insert menu's two modals. Each refuses with no song, opens the dialog, and applies the outcome through
  // `applyModelChange` so an insertion is undoable like every other edit.
  // The playhead as a musical position, for the Insert dialogs to open on. One helper so both dialogs default
  // to the same place — the current position, as the user asked.
  [[nodiscard]] InsertPosition currentPosition() const;
  void onInsertTempoChange();
  void onInsertMeterChange();
  // THE FILE PANE'S HANDLERS. `onExportDialog` is the one export entry point — the File menu and the Export
  // button both land on it, which is what "consolidate the Export entries to just Export" means in code.
  void onFileOpenRequested();
  void onFileSaveRequested();
  void onExportDialog();
  // What the last export dialog said it would do, for `--report` and the headless check.
  QString lastExportSummary_;
  // What the last insert dialog said it would do, for `--report` and the headless check — the dialog's own
  // summary, so a check reads the values the user would have confirmed rather than a re-derivation.
  QString lastInsertSummary_;
  // Whether the click-to-seek probes passed, folded into the transport self-test's verdict.
  bool seekSelfTestOk_ = true;
  // Meter and tempo are editable because both are a length-preserving two-operand change inside an
  // event (docs/09 §9.9) — the same verified export path a note edit takes.
  void cycleMeter();
  void commitTempo(const QString& text);
  // Re-read the metre from the model into the field, so a newly opened song cannot leave the field showing a
  // signature the sequence does not have. The field is read-only now, so this is the ONLY thing that writes it.
  void refreshMeterField();
  // The audio RAM budget, from the sequence's own size and the parsed bank.
  void refreshAramPane();
  // Why the metre field reads what it does, for the report: blank has two causes and they need different fixes.
  QString meterFieldDebug_;
  // The mixer's mute/solo semantics. Solo is expressed to the Player as "mute everything else" rather
  // than as a second mode, so there is one thing for the Player to know and the two controls cannot
  // disagree — the shape the Win32 shell arrived at after a round of single-solo bugs.
  void applyMuteSolo();
  void onMuteToggled(int track);
  void onSoloToggled(int track);
  void onGainChanged(int track, int gain);
  void onPanChanged(int track, int pan);
  // Pushes the stored mixer values to whatever Player currently exists. Called after every Player
  // rebuild, because an edit that rebuilds the Player would otherwise reset the whole mixer.
  void applyMixer();
  // Switch the UI language at run time — the View > Language menu and F2. It sets the locale, persists it to
  // the same settings file the remembered folder comes from, and re-words everything that can be re-worded
  // without a restart (see `retranslateUi`).
  void setLanguage(akseq::loc::Locale locale);
  // Re-resolve the strings this shell can reach from their catalog keys: the rail, the three menus and the
  // instrument pane. The views that resolve their own strings where they are drawn are NOT re-worded here —
  // that is a real gap, reported rather than hidden.
  void retranslateUi();

  protected:
  void keyPressEvent(QKeyEvent* event) override;
  // THE WINDOW'S WIDTH DECIDES THE METER PANE'S ROW COUNT, and this is where that decision is made.
  //
  // The strip cannot decide for itself: its width must be fixed for the row layout to place it, and a
  // fixed-width widget always measures its own width, so it can never observe room for anything larger. It
  // settled at 12x2 on an 800px window and a 2000px window alike. The window's width is the independent
  // variable — "smaller windows can have the 12x2, longer widths can have 24x1" — so the window decides.
  void resizeEvent(QResizeEvent* event) override;

 private:
  void buildUi();
  void applyTheme();
  void refreshFromModel();
  void populateSongList();
  // THE SONG LIST HAS TWO SOURCES. `populateSongList` lists the FOLDER of PlayStation songs;
  // `populateRomSongList` lists the songs inside an open FF4 ROM. Whichever is open is what the tab must
  // show, and the tab is repopulated on every rail change — so calling the folder one unconditionally
  // meant the FF4 songs vanished the moment the user looked at another tab and came back. This picks.
  void refreshSongList();
  void onSongActivated(int row);
  void onRailChanged(int index);
  // Shows only the Songs tab while no sequence is loaded, and tells the panes that own an empty state. One
  // function so the rail, the pane visibility and the selected tab cannot disagree about whether a song is
  // loaded — they are three views of one fact.
  void updateLoadedState();
  void onTrackSelected(int track);
  void updateInstrumentReadout();
  [[nodiscard]] int selectedTrack() const;

  // The icon rail is built here so the icons can be regenerated when the theme changes.
  QWidget* buildSidebar();
  QWidget* buildRail();
  void applyRailIcons();

  Theme theme_ = Theme::dark();
  akseq::codec::akao::Sequence seq_;
  // The flattened program image, kept because the Player needs the sequence overlay for its drum kits
  // (0xEC) and because an export has to preserve the bytes the model does not determine.
  std::vector<std::uint8_t> flattened_;
  Playback playback_;
  // The FF7 PC port's articulation names, read from names.json beside the bank. Empty until the user
  // supplies them, in which case every label falls back to the number — which is an honest fallback,
  // not a failure.
  akseq::config::InstrumentNames instrumentNames_;

  TransportBar* transport_ = nullptr;
  QWidget* rail_ = nullptr;
  // The song list lives in the Songs tab (`SongPanel::songList()`), which the shell fills and connects. It
  // used to be a member here, in a fixed left column visible on every tab; that column is gone.
  QSplitter* bodySplit_ = nullptr;
  QSplitter* verticalSplit_ = nullptr;
  // The main body: page 0 the editor, then one page per tab that needs width. A tab swaps the body
  // rather than shrinking its pane into the navigation column.
  QStackedWidget* mainStack_ = nullptr;
  ArrangementView* arrangement_ = nullptr;
  PianoRollView* roll_ = nullptr;
  EffectLanesView* lanes_ = nullptr;
  MmlView* mml_ = nullptr;
  // The MML pane's Edit/Apply/Cancel, which the Win32 pane had and the port dropped. The shell owns the
  // actions and the sequence write; the view owns the text.
  QPushButton* mmlEditButton_ = nullptr;
  QPushButton* mmlApplyButton_ = nullptr;
  QPushButton* mmlCancelButton_ = nullptr;
  InstrumentPanel* instruments_ = nullptr;
  // The Songs tab's own body — inventory §1.12.4, the 27-element detail panel. It is a page of its own
  // because the tab named Songs was showing the EDITOR, which is the Sequencer's pane: the report was
  // "the songs pane is a literal copy of the sequencer pane. None of the title/driver/etc stuff are
  // there", and both halves of that were true.
  SongPanel* songPanel_ = nullptr;
  // Fills `songPanel_` from the current song, bank and layout. Called wherever the model changes.
  void refreshSongPanel();
  // The New Song dialog, shared by the File menu and the Song panel's button so they cannot diverge.
  void openNewSongDialog();
  // (No `sidebarBody_`: the per-tab content column is gone along with the fixed left column. The rail
  // swaps tabs and the stack swaps panes, which is all the old column did.)
  int mmlTabIndex_ = 3;  // the rail's MML entry
  QString songPath_;
  std::filesystem::path songFolder_;
  int railIndex_ = 0;
  int snapMode_ = 0;
  // The last voice mask this transport was given. Kept because the strip repaints only on a CHANGE, so it
  // cannot be read back as a live value — see soundingChannelCount.
  std::uint32_t channelMask_ = 0;
  // Mute and solo are a MASK, not a single track: solo is "these tracks and nothing else", which is
  // what a mixer means by it, and the Win32 shell's comment records the round it learned that in.
  std::uint64_t mutedMask_ = 0;
  std::uint64_t soloMask_ = 0;
  // -1 = UNTOUCHED. The Player applies a mixer value only when it is `>= 0`, so -1 means "the song's own
  // volume and pan events stand" — and the mixer's units are the Player's: 0..127 volume (100 neutral)
  // and 0..127 pan (64 centre). See `ArrangementView::rowPartsFor` for why that matters.
  std::array<int, 64> gain_{[] { std::array<int, 64> a{}; a.fill(-1); return a; }()};
  std::array<int, 64> pan_{[] { std::array<int, 64> a{}; a.fill(-1); return a; }()};
  bool reverbBypassed_ = false;
  // The undo history. It carries the whole sequence AND the flattened image, because a length-changing
  // edit moves the bytes an export preserves — undoing only the sequence would leave the image
  // describing the edited song. Memory is the price and it is small next to being wrong.
  akseq::edit::UndoStack undo_;
  // The selected NOTE's identity: track plus event index inside that track. Distinct from the selected
  // TRACK, which is the arrangement pane's row selection — a note selection is inside a track, so the
  // two cannot be the same field.
  int selectedEditTrack_ = -1;
  std::size_t selectedEditIndex_ = 0;
  // The undo/redo actions, so their enabled state can follow the stack rather than being asserted.
  QAction* undoAction_ = nullptr;
  QAction* redoAction_ = nullptr;
  // The File menu's import/export items, held so `refreshEditActions` can re-evaluate them whenever the
  // song changes — an item that is enabled when it cannot work is worse than one that is disabled. QActions
  // rather than buttons because they live in a menu.
  //
  // (The status-bar HUD's `actionButtons_` list used to sit above this one. It was removed with the buttons
  // it drove, at the user's request: the status bar is a readout, and Undo/Redo are in the Edit menu.)
  std::vector<std::pair<QAction*, std::function<bool()>>> fileActions_;
  // The instrument/sample model. Three of the io_dialogs functions need it (MIDI, SF2 and the manifest),
  // and it is built from the bank the Player parsed — the same construction the instrument pane uses.
  akseq::config::InstrumentModel instrumentModel_;
  std::int32_t playheadTick_ = 0;
  std::int32_t lastTick_ = 0;
  // WHERE PLAYBACK LAST STARTED. Stop returns here rather than to zero, so a stop after working on bar 40
  // does not throw the user back to the top. `markerSet_` is false until the first play, because returning
  // to a marker of 0 that was never set would be a rewind dressed up as a marker.
  std::int32_t playbackStartTick_ = 0;
  bool markerSet_ = false;
  QTimer* playTickTimer_ = nullptr;
  std::string lastSoundingNote_;
  // The driver the current song is being edited under. A property of the SESSION, not of the sequence:
  // the format has no field for it, and pretending otherwise would mean writing an invented byte.
  std::string driverId_ = "ff7";
  bool isNewSong_ = false;
  bool draggingPlayhead_ = false;

  // SNES ROM support
  std::filesystem::path romPath_;
  std::vector<std::uint8_t> romBytes_;
  std::vector<akseq::codec::snes::SnesSongEntry> snesSongs_;
  int activeSnesSongIndex_ = -1;
  std::map<int, int> rememberedSnesMapping_;
  // When true the mapping modal is skipped and the scorer's suggestions are used directly. Set by
  // `openSnesSongForCheck(..., autoMap = true)`; false everywhere else, so a click still asks.
  bool snesAutoMap_ = false;
  // THE MODAL'S "Replace Soundbank" CHOICE. It used to be set by the dialog and then thrown away, so the
  // button did nothing an "Apply Mapping" did not. It now selects the bank the import plays through.
  bool replaceSnesBank_ = false;
  // One printable line about the bank that was built, for `snesImportReport`.
  std::string snesBankDetail_;

  void openRom(const std::filesystem::path& romPath);
  void populateRomSongList();
  bool openSnesSong(int songIndex, QString* error = nullptr, bool replaceBankForThisImport = false);
};

}  // namespace akseq::ui

