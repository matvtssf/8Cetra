// The Qt shell — docs/archive/17-qt-migration-plan.md phases Q1/Q2.
//
// This replaces the single 2,290-line drawApp() of the Win32 shell with a widget tree. The point of
// the change is structural, not cosmetic: in the Win32 version every control's rectangle was computed
// inside the paint, stashed in an AppState field, and hit-tested later by hand — which is why the
// ribbon readouts could collide with the right-anchored reverb button on a narrow window and why the
// status bar and HUD bar painted over each other. Here each region is a widget and Qt's layouts own
// the geometry, so two regions cannot overlap by construction.

#pragma once

#include "arrangement_view.h"
#include "akseq/project/project_file.h"  // project::Project in the `.8CT` save/open helpers (docs/155)
#include "effect_lanes_view.h"
#include "effect_rack_view.h"
#include "playhead_overlay.h"
#include "instrument_panel.h"
#include "insert_dialogs.h"  // `InsertPosition`, shared by the Insert handlers and the dialogs
#include "loading_progress.h"  // unified themed loading progress dialog for all loaded files
#include "mml_view.h"
#include "hex_view.h"  // `HexPane`: the hex viewer that shares the MML tab (docs/89)
#include "n64_preview.h"  // the N64 loader-built set image + driver import (docs/165-170)
#include "target_library.h"  // one target sound library per registered output driver (the 2026-11-12 rule)
#include "akseq/codec/n64/conker_import.h"  // Conker's per-track effect usage + the game's aux-bus parameters
#include "akseq/codec/n64/conker_cache.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/n64_sfx.h"  // the N64 Sound Effects tab's enumeration/decode (docs/167 §167.7)
#include "akseq/codec/gc/gc_set.h"  // the GameCube set catalogue + open-route state (docs/194)
#include "akseq/play/gc_engine.h"  // the GC DSP preview engine (docs/195)
#include "akseq/play/hub_schedule.h"
#include "akseq/hub/adaptation.h"
#include "song_list_dialog.h"  // SongListDialog::Mode — the modal the song list became
#include "song_list_pane.h"
#include "song_panel.h"
#include "piano_roll_view.h"
#include "score_view.h"
#include "snap_grid.h"
#include "timeline_scale.h"
#include "playback.h"
#include "theme.h"
#include "help_dialogs.h"  // `PreferencesState` — what the preferences pane collects
#include "mcp/akseq_debug_seams.h"  // the seam the MCP server is handed

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_source_instruments.h"  // the FF8/FF9 import's own instrument set
#include "akseq/codec/akao/akao_track_consolidate.h"  // `ConsolidateReport`: the export modal's merge report
#include "akseq/codec/genesis/fm_bake.h"
#include "akseq/codec/nes/nes_rom.h"  // NesRomProbe / decodeNesRomSong — the NES ROM import path
#include "akseq/codec/nes/nes_bank.h"  // NesBankVoiceSpec: the shared bank builder's input (docs/124 W2)
#include "akseq/codec/nes/nes_sfx.h"  // the NES Sound Effects tab's list/decode (docs/124 W2)
#include "akseq/codec/psx/ff7_iso.h"  // FF7 disc images: probe/scan/decode (docs/124 W4)
// THE SECOND ISO FAMILY (2026-10-26, the user: "I really don't think our ISO support should only work on
// FF7"): TOSE "SNTp" songs found by content on the shared disc layer (FF6 PSX / Chrono Trigger PSX), plus
// the SNES cartridge a disc can carry. Its scan/decode is engine code; the shell only lists and opens.
#include "akseq/codec/psx/sntp_iso.h"
#include "akseq/collection/song_catalog.h"  // the Music / Sound Effects catalogue both lists show (docs/124)
#include "akseq/codec/snes/akao_snes_v1.h"
// THE N-SPC CARTRIDGES (docs/132 §9): ActRaiser / ActRaiser 2 / Super Mario World, music AND sound
// effects. One façade so the shell never branches on a game: probe, list both tabs, build the
// synthetic snapshot that the ONE `.spc` path opens.
#include "akseq/codec/snes/ninspc_cart.h"
// SUPER MARIO ALL-STARS (2026-10-25 audit round): the family's other Nintendo N-SPC cartridge —
// same Earlier dialect, its own cartridge reader and its own driver id (`smas`).
#include "akseq/codec/snes/ninspc_smas_rom.h"
#include "akseq/config/instrument_model.h"
#include "akseq/config/instrument_names.h"
#include "akseq/config/driver.h"  // `MusicSystemDriver`: `runningDriver()` returns one by reference
#include "akseq/config/settings.h"
#include "akseq/sf2/sf2_import.h"  // the SF2 sound library the MIDI import can patch-match against
#include "akseq/export/hub_export.h"  // the hub-native MIDI/SF2 pair (docs/205)
#include "akseq/edit/undo.h"
#include "akseq/edit/song_edit.h"  // `ImageRewrite`: how a replaced bank reaches the exported file
#include "akseq/loc/loc.h"  // akseq::loc::Locale — the run-time language switch's parameter type
#include "akseq/play/timeline_expand.h"  // the unrolled music timeline the timed panes draw

#include <QFileInfo>
#include <QMainWindow>

#include <cstdint>
#include <filesystem>
#include <array>
#include <functional>
#include <optional>
#include <map>
#include <string>
#include <utility>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSplitter;
class QSplitterHandle;
class QStackedWidget;
class QToolButton;
class QMainWindow;
class QAction;
class QKeyEvent;
class QMouseEvent;
class QTimer;
class QFileSystemWatcher;

namespace akseq::codec::gc {
struct GcStream;  // the decoded stream a stream row loads as a two-track document (shell.cpp)
}

namespace akseq::ui {

// The NES mapper's construction site returns this by pointer; `io_dialogs.h` carries its definition.
class InstrumentMappingDialog;
class SongListDialog;
// The export modal is built by `onExportDialog` and by the `--shot-dialog export` branch; its definition is in
// `export_dialog.h`.
class ExportDialog;
class FmToSampleDialog;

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
  void setPlayState(bool playing, bool paused);
  void setReverbState(bool bypassed, bool soloed);
  // Whether the progress bar's scrub handler is installed, and a way to drive the same entry point a click uses.
  // Exposed because its ABSENCE was invisible: every other part of the scrub path was present and correct, so
  // "not wired" and "wired" looked identical from outside.
  [[nodiscard]] bool progressSeekHandlerInstalled() const;
  void progressSeekForCheck(double fraction);
  void setLoaded(bool loaded);
  void setTitle(const QString& title);
  void setPosition(double seconds, double totalSeconds, long long tick, long long lastTick);
  void setTempo(double bpm);
  void setMeter(const QString& meter);
  void setLoopState(bool hasLoop, bool looping);
  [[nodiscard]] bool loopButtonEnabledForCheck() const;
  [[nodiscard]] bool loopButtonActiveForCheck() const;
  void clickLoopButtonForCheck();
  // The loop region, in TICKS from the same loop the Player repeats, so the band on the progress bar and the
  // audio cannot describe different regions.
  void setLoopRangeTicks(long long startTick, long long endTick, long long lastTick);
  // The sequence's metre, so the bar/beat readout is computed rather than assumed to be 4/4.
  void setMeterInfo(int ticksPerBeat, int numerator);
  // THE METRE AS THE TRANSPORT IS SHOWING IT, for a snapshot. `ticksPerBeat_` and `numerator_` are this
  // class's private fields, so a caller with no widget access (the MCP debug seam) asks for the rendered
  // string rather than reaching for the two numbers. Declared here and DEFINED in shell.cpp because
  // `QLabel` is only forward-declared in this header — an inline body dereferencing `meter_` would need the
  // full definition, which is what the compiler said (C2027: use of undefined type 'QLabel').
  [[nodiscard]] std::string meterText() const;
  // WHICH OF THE 24 HARDWARE CHANNELS ARE SOUNDING, one bit per SPU voice. The transport forwards it to the
  // visualizer; the mask comes from the Player's render, so it reports the VOICES rather than the tracks.
  void setSoundingVoices(std::uint64_t mask);
  // Which track each hardware voice is serving in dynamic-allocation mode, plus the drop counter; 0xFF
  // means "not serving a track". In OneToOne mode the shell still passes the fixed mapping. The channel
  // strip uses it to label cells with the TRACK being played and mark relocated voices (docs/83 Section 4).
  void setChannelEngagement(const std::uint8_t* tracks, int count, std::uint32_t drops, bool dynamic);
  // The same, with each voice's envelope level, so the meters show loudness rather than only on/off.
  void setSoundingLevels(std::uint64_t mask, const std::uint16_t* adsrLevels,
                         const std::uint16_t* volLevels, const std::uint16_t* fullLevels,
                         int count);
  void setSoundingLevels(std::uint64_t mask, const std::uint16_t* levels, int count);
  // THE HARDWARE PROFILE THE VU STRIP IS DRESSED FOR. The handler receives 0=SFC, 1=PSX, 2=PS2, 3=N64;
  // `setSystemProfile` sets the strip's cell count and records the mode. The strip itself prints nothing:
  // the ARAM pane beside it names the hardware, so the mode label that used to sit on the strip's right
  // edge was removed as redundant (see the member comment below).
  void setSystemProfileHandler(std::function<void(int)> handler);
  void setSystemProfile(int mode, int voiceCount);
  // THE SELECTED OUTPUT TARGET'S CHANNEL BUDGET (docs/87 §3). The user's rule: "we should tint the VU meters
  // at the top ... the channel numbers from 9 to 24 should be red" when the target can sound fewer than 24,
  // while the song still plays. `24` is the PlayStation SPU's count; a Super Famicom target reports 8 and the
  // strip then paints channels beyond it red — the numbers and the trough edges - without changing a level.
  //
  // FED FROM `applyOutputTarget`, the one write that puts an output target in force, so the strip cannot
  // describe a different machine from the one the session is exporting to.
  void setChannelBudget(int channels);
  void setVirtualVoiceUsage(int active, int capacity);
  // How many meters show a non-zero level. soundingChannelCount counts LIT channels; the two disagreeing is
  // exactly how a stale feed looks, so both are reported.
  [[nodiscard]] int movingChannelCount() const;
  // The ARAM budget, forwarded to the pane. MainWindow computes it because it owns the sequence and the bank.
  // `driverRuntimeBytes` is the estimated share and `echoBytes` the reverb delay line; the pane prints all four
  // parts, so the sum it shows is the sum of what it draws.
  void setAramUsage(long long usedBytes, long long limitBytes, long long samplesBytes, long long opcodeBytes,
                    long long driverRuntimeBytes, long long echoBytes, const QString& driverName);
  // WHAT THE SAMPLE FIGURE IS MADE OF — the loaded bank's total, the song's articulations, the bank's, and the
  // programs that select no sample — for the pane's samples hint. The pane's number is the SONG's samples.
  void setAramSampleDetail(long long libraryBytes, int songArticulations, int bankArticulations,
                           int unmappedPrograms);
  // WHAT THE PANE PRINTED AND WHETHER ITS FOURTH CELL IS ON SCREEN, for `--report`. Read from the widget, so a
  // check can see the drawn result rather than re-deriving the arithmetic the pane was handed.
  [[nodiscard]] QString aramPaneReadout() const;
  [[nodiscard]] bool aramPaneDriverCellVisible() const;
  // The pane's width and the width its contents need. A clipped pane still reports its full readout text, so
  // "does the ribbon fit" is a question only these two numbers can answer.
  [[nodiscard]] int aramPaneWidth() const;
  [[nodiscard]] int aramPaneNaturalWidth() const;
  // THE ARAM READOUT'S BUDGET STATE, as the pane classified it: 0 normal, 1 near the limit (yellow), 2 over
  // it (red). Printed by `--report` so the colours a screenshot shows can be checked from a script too.
  [[nodiscard]] int aramBudgetStateForCheck() const;
  // How many of the 24 channels are lit. Exposed so --report can show it without findChild, which needs a
  // Q_OBJECT the strip does not have.
  [[nodiscard]] int soundingChannelCount() const;
  // THE EXACT MASK THE STRIP WAS LAST FED, for `--preview-song`. The count above cannot tell "fed from the
  // preview" from "fed the paused main Player's zeros" — both can read 0 or 1 — so the meter fix's claim needs
  // the value the strip was actually given, not a re-derivation from whichever Player is current.
  [[nodiscard]] std::uint64_t soundingMaskForCheck() const;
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
  // THE STRIP'S CELL COUNT AND SYSTEM MODE, for the preview-meter check: a 24-voice ff7 audition under a
  // loaded SNES song must move the strip from 8 cells/mode 0 to 24/mode 1, and stopping it must move them
  // back. `columns` alone cannot tell 24 from 48 (both arrange as 24 across), so the count and the mode are
  // each read from the write that set them.
  [[nodiscard]] int channelStripCellCount() const;
  [[nodiscard]] int systemProfileModeForCheck() const;
  // Tell the meter pane how many columns to lay out. Called from MainWindow::resizeEvent, because the
  // window's width is the only non-circular measurement available.
  void setChannelColumns(int columns);
  [[nodiscard]] int channelStripWidth() const;
  [[nodiscard]] int channelStripHeight() const;
  // THE STRIP'S ARRANGED HEIGHT — the fixed height setColumns() enforces, read from the constraint rather
  // than from `height()`. A widget that has not been laid out yet (a bare `--selftest-ui` launch with no
  // song, where the transport is hidden) still has height() 0 although its arrangement is already decided,
  // and the PS2 second-row regression is exactly a number the arrangement kept (38 for 48 cells).
  [[nodiscard]] int channelStripArrangedHeight() const;
  // THE SNAP PANE (the user, 2026-10-24): a pane BETWEEN the transport pane and the VU meter pane, holding the
  // snap toggle, the eleven-level snap dropdown and the triplet/dotted modifiers. The bar owns the widget
  // because it owns the header's panes; the SHELL owns the grid, because the panes that snap are the shell's.
  [[nodiscard]] class SnapPane* snapPane() const noexcept { return snapPane_; }
  // THE METRONOME BUTTON (the user, 2026-10-24): under the tempo / time-signature column, the same width as that column
  // and short enough not to push its two rows. The transport owns the control; the SHELL owns the beat clock and the
  // sounds, because it is the side that knows the song's metre and the playhead.
  void setMetronomeState(bool on);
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
  // THE EFFECT'S WORD IN THE RUNNING DRIVER'S HARDWARE ("Reverb" on a PlayStation target, "Echo" on a Super
  // Famicom one). The ribbon's reverb button is icon-only, but its solo hint names the effect, so the word
  // lives here rather than being resolved in `retranslate` from the format's catalog value.
  void setEffectName(const QString& name);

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
  void reverbSoloToggled();
  void snapRequested();
  // The snap pane's grid changed. One signal for the whole pane (see SnapPane): the shell re-reads the grid
  // rather than tracking five controls.
  void snapGridChanged();
  // The metronome switch was pressed. The shell starts or stops the beat clock and the clicks.
  void metronomeToggled(bool on);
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
  void paintEvent(QPaintEvent* event) override;

 private:
  void updatePlayStyle();
  void updateStopStyle();
  void updateLoopStyle();
  void updateReverbStyle();

  Theme theme_;
  QLabel* title_ = nullptr;
  class TransportButton* play_ = nullptr;
  class TransportButton* stop_ = nullptr;
  // Rewind to the START of the song. A transport without it makes the user drag the playhead back by hand,
  // and Stop (which returns to where playback began) is deliberately not the same control.
  class TransportButton* rewind_ = nullptr;
  // Where playback last STARTED. Stop returns here rather than to zero, so a stop after working on bar 40
  // does not throw the user back to the top — the shell sets it and the transport only reports whether a
  // marker is set, so the transport never has to know what a tick is.
  bool markerSet_ = false;
  bool hasSong_ = false;
  QLabel* position_ = nullptr;
  QLabel* tick_ = nullptr;
  // THE BIG READOUT: "{bar}.{beat}" largest, with the elapsed time under it. Bars are computed from the
  // sequence's own meter, set through the same `SongFacts` the Song panel shows rather than recomputed.
  class BarBeatTickWidget* bars_ = nullptr;
  // Loop and Snap are CHECKABLE ICON BUTTONS, not labels: both are modes the user changes, and the Win32
  // ribbon let them be changed from where they were shown.
  class TransportButton* loopButton_ = nullptr;
  // The snap pane itself: the toggle, the level dropdown and the two modifiers. Its grid comes back to the
  // shell through `snapGridChanged`.
  class SnapPane* snapPane_ = nullptr;
  class TransportButton* reverbButton_ = nullptr;
  // The metronome switch, in the tempo column under the metre.
  class QPushButton* metronomeButton_ = nullptr;
  // The progress bar. Painted, because it also shows the loop region and a QProgressBar cannot carry a Theme
  // colour without a stylesheet full of literals.
  class TransportProgress* progress_ = nullptr;
  // THE CHANNEL VISUALIZER, to the right of the transport. 24 indicators, lit from the Player's VOICE mask —
  // see `setSoundingVoices`. A class defined in shell.cpp, hence the pointer.
  class SpuChannelStrip* channels_ = nullptr;
  QPushButton* vuAdsrBtn_ = nullptr;
  QPushButton* vuVolBtn_ = nullptr;
  QPushButton* vuFullBtn_ = nullptr;
  // NOTHING LABELS THE STRIP'S HARDWARE MODE ANY MORE, and that is the final state after two user
  // requests: the four unclickable SFC / PSX / N64 / PS2 pseudo-buttons went first ("Remove the unclickable
  // buttons on the right side of the VU meter and replace it with just the one label..."), then the single
  // label itself ("the ARAM pane ... it's redundant. Let's do that, remove the label please"). The ARAM
  // pane beside the strip is what names the hardware; the mode below is kept only because the preview
  // checks read it back through `systemProfileModeForCheck` and the handler forwards it.
  std::function<void(int)> systemProfileHandler_;
  int systemProfileMode_ = 1;  // PSX until the session says otherwise
  // THE AUDIO RAM PANE, across the top of the ribbon. A class defined in its own header.
  class AramPane* aramPane_ = nullptr;
  // THE FILE PANE, leftmost in the banner. A class defined in shell.cpp, hence the pointer.
  class FilePane* filePane_ = nullptr;
  QLineEdit* tempo_ = nullptr;
  QLabel* meter_ = nullptr;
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
  bool looping_ = false;
  // THE LAST POSITION AND PLAY STATE, kept ONLY so `retranslate` can re-word the readouts that carry a word
  // rather than a number — the tick sentence is `tick {tick} / {last}`, so a language switch has to re-send the
  // same numbers through the same sentence to change the word (docs/21). `playing_` decides which of the two
  // play/pause tooltips applies, which is otherwise only knowable from the button's icon.
  bool playing_ = false;
  bool paused_ = false;
  bool reverbBypassed_ = false;
  bool reverbSoloed_ = false;
  // The running driver's word for the song-level effect, pushed by the shell (`setEffectName`). Kept so a
  // language change re-words the solo hint with the same hardware word rather than the format's.
  QString effectName_ = QStringLiteral("Reverb");
  double lastSeconds_ = 0.0;
  double lastTotalSeconds_ = 0.0;
  long long lastTickValue_ = 0;
  long long lastTickMax_ = 0;
  // The last voice mask this transport was given. Kept because the strip repaints only on a CHANGE, so it
  // cannot be read back as a live value — see soundingChannelCount.
  std::uint64_t channelMask_ = 0;
};
// The shell. Phase Q1 lays out every top-level region the Win32 app has; later phases fill them in.
class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  explicit MainWindow(QWidget* parent = nullptr);
  ~MainWindow() override;

  // Opens a .minipsf through the same three core calls the Win32 shell uses.
  bool openSong(const QString& path, QString* error);
  // Opens an RSN/RAR/ZIP archive into a managed staging folder and opens the Song List picker.
  bool openArchiveFile(const std::filesystem::path& archivePath, bool showDialog = true);

  // THE SONG LIST IS A MODAL. Opened after a song source is loaded — a folder chosen in the Open flow,
  // a ROM read, or a .minipsf passed on the command line — it lists what can be opened beside what the
  // selection IS, and performs the load the user accepts. Public because main() opens it after a
  // command-line load, once the window is on screen.
  bool showSongListDialog(SongListDialog::Mode mode);
  // THE MODAL THAT MUST NOT OPEN MID-CHECK. Every selftest, screenshot and report run loads songs through
  // the same paths a user does; a modal would block the timer that runs the check. Set once from main()
  // when any check flag is present.
  void setSuppressModals(bool suppress) { suppressModals_ = suppress; }

  // THE UPDATE CHECK (docs/146). Called once from main() after the window is shown; the policy (packaged
  // release only, once a day, never during a screenshot/selftest run) lives in ui/update_flow.cpp. The Help
  // menu's manual check goes through the same flow with `userInitiated` set.
  void maybeAutoCheckForUpdates(bool checkRun, bool disabledByFlag, const std::string& sourceOverride);
  void maybeOfferCrashRecovery(bool checkRun);

  void setShowKeyboardVelocityMeter(bool show) {
    if (instruments_ != nullptr) instruments_->setShowVelocityMeter(show);
  }

  [[nodiscard]] bool hasSong() const { return !seq_.tracks.empty(); }
  [[nodiscard]] bool isSongUnsaved() const { return hasSong() && (isNewSong_ || undo_.canUndo()); }
  // THE DEBUG SEAM, AS A NESTED CLASS. It reads the sequence, the flattened image, the Playback and the
  // mute/solo masks — all private, and correctly so. Nesting it is how it gets that access: a nested class
  // is a member, so the compiler grants it the enclosing class's access without widening the public
  // surface by a single method. Defined at the bottom of `shell.cpp`, next to the state it reads; the
  // interface it implements is `akseq::mcp::DebugSeam` (ui/mcp/akseq_debug_seams.h), so the MCP transport
  // file never sees a widget header (docs/47 §2.4).
  //
  // THE NAME IS NOT `DebugSeam`, AND THAT IS LOAD-BEARING. Called `DebugSeam` it shadows the interface of
  // the same name inside the class's own scope, and the `: public akseq::mcp::DebugSeam` base clause then
  // resolves to the class BEING DEFINED — which is a compile error at best and a silent loss of the
  // enclosing class's access at worst. Renamed after that was measured.
  class ShellDebugSeam;
  // WHETHER THE MCP TRACE WAS ASKED FOR, kept on the WINDOW because the answer has to outlive the Player:
  // the server enables tracing when it starts, which is usually BEFORE any song is loaded and therefore
  // before any Player exists, so the request has to be re-applied by the next `loadSong`.
  bool mcpTraceRequested_ = false;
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
  // The arrangement's last paint and the zoom pump's per-frame numbers — the 60fps question is
  // answered by NUMBERS PER PANE, not by the notation's number alone: one zoom frame is the pump
  // tick PLUS every pane it repaints, and "smooth" is whether that total fits the display's budget.
  [[nodiscard]] double arrangementPaintMs() const;
  [[nodiscard]] double rackPaintMs() const;
  [[nodiscard]] double zoomPumpLastMs() const { return zoomPumpLastMs_; }
  [[nodiscard]] double zoomPumpMaxMs() const { return zoomPumpMaxMs_; }
  [[nodiscard]] int zoomPumpFrames() const { return zoomPumpFrames_; }

  // Point the sidebar at a folder of songs and fill the list. Used by --folder and by the folder
  // picker; a bare launch takes the remembered folder from settings instead.
  void setSongFolder(const std::filesystem::path& folder);

  // A printable dump of the region geometry, for diagnosing layout without reading a screenshot.
  [[nodiscard]] std::vector<std::string> geometryReport() const;
  // The Score tab's printable facts (docs/149): systems, staves, notes, rests, annotations, meter state.
  // Exists so the sheet-music page is checkable from a headless run and not only by looking at a screenshot.
  [[nodiscard]] std::string scoreReport() const;
  // The Score tab's print path without a dialog: renders the sheets to a PDF for `--score-print-pdf`, so the
  // PDF's page count can be compared with the layout's sheets.
  [[nodiscard]] std::string scorePrintPdfForCheck(const QString& path);
  // The 128 program names the Score page labels its staves with, from the loaded bank's own vocabulary (the
  // user's 2026-10-26 report: the page said "Program 46" where it should say "horn"). Const because it only
  // reads the Player's bank and the instrument model.
  [[nodiscard]] std::vector<std::string> scoreProgramNames() const;
  // The Score header bar, drivable without a mouse for a screenshot/check.
  void setScoreGroupingForCheck(int grouping);
  void setScorePartForCheck(int partIndex);
  void setScoreKeyForCheck(int keyMode);
  void setScoreDensityForCheck(int density);
  void setScoreResolutionForCheck(int resolution);
  void setScoreEffectsForCheck(bool on);
  void setScoreInstChangesForCheck(bool on);
  // The transport's own state: position, tempo, loop and the audio device's status. Printed rather
  // than eyeballed, so "is it actually playing" is a fact and not a look at a playhead.
  [[nodiscard]] std::vector<std::string> transportReport() const;
  // Starts playback as if the play button had been pressed, for a headless check.
  void startPlaybackForCheck();
  // Scroll the shared axis, then push it into every pane the way `scaleChanged` does. Used by a headless
  // check because a painting defect that only appears while scrolled cannot be seen without scrolling.
  void hScrollForCheck(int x);
  // Zoom the shared axis the way the `h+` button does, then report what each pane resolved.
  void hZoomForCheck(double factor);
  // KEEP THE POSITION INDICATOR ON SCREEN. Called from the transport poll with the current tick; scrolls the
  // shared axis only when the bar would otherwise leave the visible body, so a playing song follows itself
  // instead of running off the right edge.
  //
  // Returns whether it scrolled, so a headless check can assert the follow happened rather than inferring it
  // from a screenshot.
  bool followPlayhead(std::int32_t tick);
  // THE VIEW, REMEMBERED. `true` applies the stored scale and vertical zooms; `false` writes the current ones
  // back. Called after the axis is built and whenever the user changes a zoom.
  //
  // The settings file already had `notationZoom` and `arrangementZoom` parsed and written and NOTHING read or
  // set them, so the app was storing two zoom fields it never filled in and restoring two values it never
  // applied. This is what makes them mean something.
  void applyStoredViewSettings();
  // Live UI theme reload and quick soft restart
  void reloadUiTheme();
  void restartApplication();
  bool restoreRestartSession();

  // The horizontal scale the settings file holds, or 0 for "fit". Read ONCE and kept, because the fit pass runs
  // many times and re-reading the file on each would be a disk hit per resize — and because the value must
  // survive the constructor, which cannot apply it before the panes exist.
  double storedPixelsPerTick_ = -1.0;   // -1 means "not read yet"
  // THE MODE, SEPARATE FROM THE NUMBER. `true` means "fit the whole song", which is what a first run wants and
  // what a NEW SONG should get; `false` means the user chose an absolute scale and every song opens at it.
  //
  // Storing only the number conflated the two, and that is the defect this pair fixes: a remembered scale was
  // re-applied to every song loaded after the first, so switching songs kept the old song's scale.
  bool storedFit_ = true;
  // WHETHER THE STORED SCALE HAS ALREADY BEEN PUSHED INTO THE AXIS. A restore happens once, at startup; without
  // this flag the fit pass would re-apply the remembered number on every resize and the view could never be
  // fitted again — and worse, `saveViewSettings` would keep writing a scale the user never chose. That second
  // half is the defect docs/30 records: a scale that came from the FILE was recorded as this session's choice.
  bool storedScaleApplied_ = false;
  void setEditorDetached(bool detached);
  [[nodiscard]] bool isEditorDetached() const noexcept { return editorDetached_; }
  void layoutDetachedPlayheadOverlay();
  void updateDetachedWindowTitle();
  void setPlayheadsTick(std::int32_t tick);
  void setPlayheadsTickF(double tickF);
  void applyStoredDivider();
  // THE USER'S LABEL-COLUMN WIDTH, the one number the arrangement's divider moves and the shared timeline
  // axis, the lanes and the piano roll all start at. Loaded from the settings file, applied to the views, and
  // written back on every drag.
  int timelineOrigin_ = akseq::config::kDefaultTimelineOrigin;
  // Records BOTH handle positions from the live splitter into `storedDividerPercent_` /
  // `storedDividerPercentRack_` - the numbers `saveViewSettings` writes and `applyStoredDivider` restores.
  // Called by the mouse-gated drag handler, and directly by `dividerSelfTest` so the persistence path can be
  // exercised without a mouse.
  void rememberDividers();
  // THE TRACK LIST'S DIVIDER IS DRAGGED BY US. Qt's own drag path does nothing for a splitter's FIRST handle
  // here - measured, and the user's own report - so `eventFilter` implements that one handle's drag on the
  // same numbers the rest of this code uses. See the long note on the filter itself.
  QPointer<QSplitterHandle> dividerHandle0_;
  bool divider0Dragging_ = false;
  int divider0StartY_ = 0;
  QList<int> divider0StartSizes_;
  int storedDividerPercent_ = 42;
  int storedDividerPercentRack_ = 25;
  bool storedDividerApplied_ = false;
  [[nodiscard]] bool storedViewIsFit();
  [[nodiscard]] double storedViewPixelsPerTick();
  // THE ONE SETTINGS FILE THIS SESSION READS, resolved once: the session's own written path if there is one,
  // otherwise the first candidate that EXISTS. Every reader goes through it, because two readers that each
  // resolve their own path can disagree — which is exactly how the restore came to do nothing.
  [[nodiscard]] std::filesystem::path readableSettingsPath();
  void saveViewSettings();
  // THE WINDOW'S PLACE AND SIZE, REMEMBERED. `true` restores from the settings file with the fail-safes below;
  // `false` writes the current geometry. Separate from the view settings because the window's rectangle is
  // meaningless before the window exists, and the view's scale is meaningless before the panes do.
  void restoreWindowGeometry();
  // Open the Nth song in the current folder, as if the user had clicked it. Returns false when there is no such
  // row. For the headless check that a zoom survives a song CHANGE.
  bool openSongByIndexForCheck(int index);
  // START THE SONG LIST'S PREVIEW FOR FOLDER ROW `row`, through the Songs tab's own Preview button (the shipped
  // `previewPlayRequested` connection, not the slot behind it). Added for the VU-meter work (the user,
  // 2026-11-03: "Is there a way to make the VU meters play when a song is previewing?"): the meters have to be
  // photographed while a preview is RUNNING, and no existing flag starts one. Returns false when the row or the
  // pane does not exist. For a headless check, pair it with `--exit-after`; for a picture, with `--screenshot`.
  bool previewSongByIndexForCheck(int row);
  // THE CHANNEL STRIP'S OWN STATE WHILE A PREVIEW PLAYS, for `--preview-song`: `previewing=` reads the sandbox
  // flag, `moving=`/`lit=` read back what TransportBar was last given (the painted state's inputs, not a
  // re-derivation from the player), and the masks are the strip's last feed, the preview Player's current mask
  // and the main Player's current mask. A dark strip and a broken check look identical without these numbers.
  [[nodiscard]] std::string channelMeterReport() const;
  // The axis's resolved scale and mode, for the same check: "did the new song fit, or keep the old scale?"
  [[nodiscard]] double scaleForCheck() const;
  [[nodiscard]] bool scaleIsFitForCheck() const;
  void saveWindowGeometry(akseq::config::Settings& settings) const;
  // The screens' usable rectangles, converted from Qt so `config::windowRectIsReachable` can judge them without
  // knowing about Qt.
  [[nodiscard]] std::vector<akseq::config::WindowRect> screenRects() const;
  // A summary of what the restore decided, for the headless report: "no geometry saved", "restored at
  // x,y wxh", or "the remembered position was off-screen, so it opened centred".
  std::string windowGeometryReport_;
  // Which branch the scale resolution took, and the numbers it decided on.
  std::string zoomFitReport_;
  // How many times a scale resolution asked for another pass because the pane could not be measured yet.
  // Bounded by `resolveTimelineScale`, because "ask again" with no bound is a spin.
  int scaleRetries_ = 0;
  // WHETHER THE USER HAS TOUCHED THE HORIZONTAL ZOOM THIS SESSION. Once they have, `resolveTimelineScale` must
  // never re-fit: it re-runs on every resize and on every pass, so without this a zoom was undone immediately
  // and the controls read as dead. This is the flag that makes "the zoom must persist" true DURING a session, not
  // only across one.
  bool userChoseScale_ = false;
  // Whether a FIT was genuinely measured this session. `TimelineScale::pixelsPerTick()` cannot answer this: it
  // returns an internal fallback from `span` when no scale was chosen, so `!isFit()` is true for a fit that was
  // never resolved. Tracked explicitly because the difference decides whether a scale is written to the file.
  bool scaleFitResolved_ = false;
  // The notation's REAL body width, as reported by the pane itself. The shell cannot measure it: `viewport()` read
  // from outside reads the widget's unlaid-out 100x30 default, and a fit computed from that is many times too
  // small. -1 means the pane has not reported yet.
  int reportedBodyW_ = -1;
  // What the last settings save decided about the axis mode.
  std::string saveModeReport_;
  // The tick range the song's notes actually occupy: the first note's start to the last note's end. Fitting to
  // this - rather than to the whole timeline including silence and trailing loop passes - is the user's
  // definition: "first note left side, last note right side".
  [[nodiscard]] std::pair<std::int32_t, std::int32_t> contentNoteRange() const;
  // The pane's own geometry at the moment the scale was resolved, for diagnosing an unmeasurable viewport.
  std::string chainReport_;
  // Write the current view, change it, read it back, and restore. Returns a printable verdict: this is the
  // only way to know the settings file actually carries the view, because a screenshot cannot see tomorrow's
  // launch and `--exit-after` used not to reach `closeEvent` at all.
  [[nodiscard]] std::string viewPersistenceSelfTest();
  // The same verdict as LINES, because the report is a vector of lines and this check produces a paragraph.
  [[nodiscard]] std::vector<std::string> viewPersistenceSelfTestLines();
  // Where the settings file is, and what the last write said. Reported because "the view did not survive" has
  // two very different causes — the file was never written, or it was written and not read back — and a
  // round-trip check cannot tell them apart on its own.
  [[nodiscard]] std::string settingsPathReport() const;
  // What the recent-song ROUTE did, for `gate_song_info`: how many ROM-song opens reached the recorder and
  // the entry the last one handed it. See the members near `recentSongs_` for why the gate cannot read the
  // settings file instead (a check run suppresses the write by design).
  [[nodiscard]] QString recentRecordingReportForCheck() const;
  // Plays the OPEN document past its end and reports whether the transport finished. For gate_song_info's
  // one-shot sound-effect check (docs/213): before the fix a looped effect sample kept the session playing at
  // the end tick forever, so `finished=0` is the failing answer.
  [[nodiscard]] QString soundEffectOneShotReportForCheck();
  // What the STORED VIEW was, as this session read it at startup. Reported so "the zoom came back wrong" can be
  // attributed to the read, the apply, or the fit pass rather than guessed at.
  std::string storedViewReport_;
  // What the fit pass in `refreshTimelineScale` saw and did. Separate from the read above, because "the zoom
  // came back wrong" has two halves and only one of them can be at fault.
  std::string lastSettingsError_;
  // THE FILE THIS SESSION ACTUALLY USES. Empty until the first successful write, at which point it becomes the
  // one path both the write and the read name — so the app cannot end up writing one settings file and reading
  // another, which is what a fallback write plus a first-existing read would otherwise do.
  std::filesystem::path settingsPath_;
  // Resolve it once: the remembered path if there is one, else the first candidate.
  [[nodiscard]] std::filesystem::path activeSettingsPath();

  // -------------------------------------------------------------------------------------------
  // THE PREFERENCES PANE'S OWN STATE, as the session is actually running it.
  //
  // `audioSettings_` is what the device was opened with, not what the pane last showed, so the panel
  // and the stream cannot disagree: a rate that failed to open is reported as the stream's error and
  // the setting stays what it is. The MIDI port names are recorded even though nothing routes them
  // yet, because the pane has to report the user's choice.
  //
  // The MCP fields are the SESSION's: `mcpActive_` is whether the seam was asked to run, and
  // `mcpStatus_` is the server's own answer, which is what the pane displays.
  akseq::audio::AudioOutputDesc audioSettings_;
  // THE MIDI/SF2 EXPORT'S PERSISTED OPTIONS (docs/205): loaded with the rest of the preferences and written back
  // with them, so the modal opens on the user's own last choice rather than a built-in default.
  akseq::exporter::MidiSf2ExportOptions midiSf2Options_;
  std::string midiInputName_;
  std::string midiOutputName_;
  bool mcpActive_ = false;
  int mcpPort_ = 0;
  std::string mcpStatus_ = "not started";
  bool vstBridgeEnabled_ = false;
  std::string vstBridgeInstallPath_;
  // The seam handed to the MCP server. Owned by the server for the life of the process once started,
  // so it is deliberately not deleted here (see `ui/mcp/akseq_mcp.h`).
  akseq::mcp::DebugSeam* mcpSeam_ = nullptr;
  // Read the audio/MCP/VST half of the settings file into the members above and APPLY it. Called once
  // at startup, before the first song is loaded, so the first stream is already the chosen one.
  void applyPersistedPreferences();
  // Start or stop the MCP seam to match `mcpActive_`/`mcpPort_`, and record what happened in
  // `mcpStatus_`. Idempotent: the pane's Apply and the startup path both call it.
  bool syncMcpServer();
  // The state the Preferences pane opens with, assembled from the members above.
  [[nodiscard]] PreferencesState preferencesState() const;
  // Apply a state the pane returned. Restarts the audio device when the stream settings changed,
  // re-applies the reverb level and locale, persists, and reports each step's outcome in the status
  // line.
  void applyPreferences(const PreferencesState& state);

  // Drive the follow across its three cases — well inside the body, past the right margin, and back before the
  // left one — and report what each did. Returns a printable summary.
  [[nodiscard]] std::string followSelfTest();
  // How many times the follow has scrolled, and how many times it deliberately did not. Counted because
  // "the view follows" and "the view is stuck" look the same in a single still image.
  [[nodiscard]] int followScrollCount() const { return followScrolls_; }
  [[nodiscard]] int followHeldCount() const { return followHolds_; }
  // Select a track as if its arrangement row had been clicked, for a headless check. Goes through the
  // same signal path the click does, so it cannot leave the panes in a state a click could not.
  void selectTrackForCheck(int track);
  // Select a rail tab as if its icon had been clicked, for a headless check.
  void selectRailForCheck(int index);
  // Select a 1-based sample row on the Samples page, for a headless check (docs/175 WP-I): the PWM Pulse
  // group exists only while the PWM row itself is selected, and a still image of it needs that selection.
  void selectSampleForCheck(int sampleId);
  void selectPwmSampleForCheck();
  // Select a 1-based instrument row on the Instruments page, for a headless check (docs/221): the tracker
  // envelope section follows the selected instrument, so a still of a filter-envelope instrument needs it.
  void selectInstrumentForCheck(int instrumentRow);
  void selectEnvelopeKindForCheck(int kind);
  // Select an effect rack tab by index, for a headless check.
  void selectRackTabForCheck(int tabIndex);
  // THE TRACKER'S CHORD EXPANSION, drivable without a mouse. The user asked for "an option to go one level
  // deeper to show all the notes playing on that track" when a channel carries simultaneous notes; a still
  // image of the collapsed grid cannot show that the option changes the grid, so the flag exists to take
  // the second image. Returns the pane's own readback, so a check can assert what was actually set.
  bool setTrackerChordExpansionForCheck(bool expanded);
  // MUTE/SOLO FOR A TRACKER SCREENSHOT. Applies the shell's real handlers, so the still image shows the state
  // the product would show, not a paint override. 0 means "that mask empty".
  void setTrackerMuteSoloForCheck(int mutedTrack1Based, int soloedTrack1Based);
  // THE SNAP GUIDE FOR A SCREENSHOT (the user, 2026-10-24). A guide line follows the POINTER, which a headless
  // screenshot does not have, so this turns snap on and asks all three panes for the guide at `x` — the same entry
  // point a mouse move uses, not a paint override.
  void setSnapGuideForCheck(int x);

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
  // THE DIRECTORY THE OPEN ROM CAME FROM. A song's `.spc` snapshot sits BESIDE its ROM, and `songFolder_`
  // is the PSF folder -- measured: it resolved to .../FF7PSF, so a snapshot lookup through it found
  // nothing and the fallback silently did not fire.
  std::filesystem::path snesRomFolder_;
  // THE BANK THE LOOP-START CONTROL IS EDITING, held here because the panel and the pane keep a RAW POINTER to
  // it (`InstrumentPanel::setBank(const AkaoBank*)`). A local `shared_ptr` inside the edit handler freed the
  // bank the moment the handler returned, so the pane then decoded from freed memory -- which is what "the
  // waveform disappears when I change the loop" was. The owner lives here, so the pointer the panels hold stays
  // valid. This is shell.h, so the type is spelled out with a forward declaration above it rather than an
  // include; see the `akao_bank.h` include at the top of this header.
  std::shared_ptr<const akseq::play::AkaoBank> loopEditedBank_;
  // THE SOURCE A SONG WAS OPENED FROM, for the "[source] title" subtitle. Empty falls back to the song's
  // own title, which is what the old code always used -- and that produced "[The Battle] The Battle".
  QString songSourceLabel_;
  // THE FF5 SNAPSHOT'S EQUIVALENT, and it lives here rather than with the other SNES entry points for
  // the same reason they do: a `.spc` is reachable only through a file dialog and the Open modal,
  // neither of which a script can drive. A `.spc` is ONE song with no index to choose, so this is one
  // call and it goes through the SAME `openSpc` a user's clicks call.
  // `label` NAMES THE SONG WHEN IT IS NOT THE FILE. An FF5 ROM song is chosen from a generated table and
  // has no `.spc` of its own, so the caller synthesises the image and passes the song's title here;
  // without it the title bar and Song Info would show the ROM's filename for all 67 songs.
  bool openSpc(const std::filesystem::path& spcPath, QString* error = nullptr,
               const QString& label = {}, bool replaceBank = false);
  // THE BYTE-LEVEL ENTRY the two callers share: `openSpc` reads the file and delegates here, and the FF5
  // ROM route synthesises the image in memory and calls this directly. One implementation, so a fix in the
  // FF5 import cannot reach one route and miss the other.
  //
  // `replaceBank` IS THE MAPPING MODAL'S "Replace Soundbank" ANSWER, for a caller with no modal. The FF5
  // import reads `snesForceReplaceBank_` to decide the converter's `useSampleIdsAsPrograms`, and nothing on
  // the `.spc` route used to set it, so `--replace-bank` was accepted and ignored there: every scripted FF5
  // measurement ran on the FF7 bank, whose unity keys are ~37-40 against the FF5 bank's 69-74, so high notes
  // hit the 14-bit register ceiling and flatlined at 16383.
  //
  // `fromRom` SAYS WHICH ROUTE THIS IS, and it decides one default: a song imported from its own
  // cartridge uses that game's own sample bank, not the FF7 bank. Without it every FF5 ROM import played
  // FF7 instruments with the FF5 sequence's converted ADSR, because the per-game builder's success was
  // not acted on (only the ARAM auto-bank set `replaceSnesBank_`). The mapping modal's answer still
  // overrides, so "Arrange to Driver" remains available.
  bool openSpcBytes(std::vector<std::uint8_t>& bytes, QString* error, const QString& label = {},
                    bool replaceBank = false, bool fromRom = false);

  // ---- IMPULSE TRACKER (.it) — THE USER'S 2026-10-24 REQUEST (docs/138) ----------------------------
  //
  // A .it module is a STANDALONE FILE, not a PSF/SPC/ROM container: the driver registry's `it` input driver
  // decodes and imports it through the same plugin contract every other source uses (64 channels -> tracks,
  // envelopes/LFOs baked into the sequence, samples + instruments into the bank and the InstrumentModel, the
  // volume column's per-note velocity into `velocities_`). This is the one route the file dialog, a command
  // line and the song list all take.
  bool openItModule(std::vector<std::uint8_t>& bytes, QString* error, const QString& path,
                    const QString& label, const QString& formatTag = QString());
  // Shared post-import adoption for standalone driver imports (IT, VGM/VGZ, CDA
  // sidecars, Sonic 1 SFX).  The caller owns the import Result; this moves its
  // sequence/bank/model into the session and installs the native playback.
  bool adoptImportedSong(akseq::base::Result<akseq::driver::ImportedSong>& imported,
                         std::vector<std::uint8_t>& bytes, QString* error, const QString& path,
                         const QString& label, const QString& formatTag);
  // Sonic 1 ROM: list the 49 scanned sound effects in the normal catalogue
  // dialog, then import the chosen SFX through the SMPS 68k decoder.
  bool openSonic1Rom(const QString& path, QString* error);
  bool loadSonic1DriverSound(const std::vector<std::uint8_t>& rom, int soundId, const QString& path,
                             QString* error);
  bool openSonic2Rom(const QString& path, QString* error);
  bool loadSonic2DriverSound(const std::vector<std::uint8_t>& rom, int soundId, const QString& path,
                             QString* error);
  bool openSonic3Rom(const QString& path, QString* error);
  bool loadSonic3DriverSound(const std::vector<std::uint8_t>& rom, int soundId, const QString& path,
                             QString* error);
  bool openChaotixRom(const QString& path, QString* error);
  bool loadChaotixDriverSound(const std::vector<std::uint8_t>& rom, int soundId, const QString& path,
                              QString* error);
  // Streets of Rage 1-3 / Bare Knuckle: the three original 68000 (and SoR3 Z80)
  // drivers, their music and their game sound effects.
  bool openSorRom(const QString& path, QString* error);
  bool loadSorDriverSound(const std::vector<std::uint8_t>& rom, int gameNumber, int soundId,
                          const QString& path, QString* error);
  bool openSonicCdIso(const QString& path, QString* error);
  bool loadSonicCdPcmSound(const std::filesystem::path& isoPath, int bankIndex, int soundId,
                           const QString& path, QString* error);
  bool loadSonicCdFmSound(const std::filesystem::path& isoPath, int soundId,
                          const QString& path, QString* error);
  // THE .it OUTPUT DRIVER. The model + bank + the session's two side tables encode to a complete module and
  // the bytes ARE the file (`OutputForm::ModuleFile`); `driver::writePsf` refuses them by name, so this is a
  // verbatim write and NOT a PSF wrapper.
  // THE CENTRAL FORMAT'S OWN BANK FOR A PCM TARGET (docs/233 §233.10): the hub score + hub material baked into a
  // portable bank, so an export plays the waves the editor plays instead of a GameCube-to-PSX re-resolution.
  // Returns nullptr (and a NAMED note) when the session has no hub material.
  const akseq::play::AkaoBank* hubMaterialBankForExport(std::shared_ptr<const akseq::play::AkaoBank>& keep,
                                                        std::vector<std::string>& notes);

  bool exportItModule(const QString& outPath, QString* error);
  // THE N64 MML WRITER'S SHELL SIDE (docs/165-170, docs/167 §167.10): `OutputForm::SequenceFile` bytes are
  // a COMPLETE file and are written verbatim — never wrapped in a PSF/SPC container. The report text says
  // the file is the song program and plays with the user's original N64 sound bank/set.
  bool exportN64Sequence(const QString& outPath, QString* error);
  // A Velocity-tab drag: write the note's entry in the side table (the model is untouched — AKAO has no
  // velocity byte), snapshot undo and rebuild the Player so the edit is audible immediately.
  bool commitVelocityEdit(int track, std::uint32_t noteOffset, int velocity);
  // Push the current velocity state into the two lane views. Null is the ordinary non-IT case; the rack then
  // reports no Velocity lane at all, which is the model's own "no velocity state" answer.
  void applyVelocityExtensionToViews();
  // A DOCUMENT THAT IS NOT AN IT MODULE HAS NO VELOCITY EXTENSION. Called by every non-.it open path and by
  // New Song, so a velocity table cannot survive into an FF7/SNES/NES document.
  void clearVelocityExtension();
  // THE PREVIOUS DOCUMENT'S DECODED SOURCE SAMPLES ARE NOT THIS DOCUMENT'S. `nativeSamples_` holds decoded PCM
  // for GC/Wii documents (and user-imported WAVs), and the Samples tab prefers a native sample over the bank's
  // when their ids collide. Called by every document load so a TP PCM row cannot shadow an NDS bank sample
  // (2026-12-14: FF4 DS Town Theme after TP field_link_night showed 126528 TP samples under the DS sample list).
  void clearNativeSamples();
  // WHAT THE USER ACTUALLY OPENED (2026-12-14): one append-only line per successful load, in `loads.log` beside
  // the active settings file, so a bad load order can be read back later.
  void appendLoadLog(const QString& line);
  [[nodiscard]] const akseq::edit::NoteVelocities* noteVelocities() const { return velocities_.get(); }
  // What the undo stack should snapshot with the sequence: the live table, or the empty extension for the
  // documents that have none (the default argument every existing commit site passes explicitly).
  [[nodiscard]] const akseq::edit::NoteVelocities& undoVelocities() const;

  // A V4 SNAPSHOT (Final Fantasy VI's driver, or Chrono Trigger's modified copy of it), opened from a
  // `.spc`. Separate from `openSpcBytes` so the FF5 path keeps its shape: this route does not need the FF5
  // driver probe, the FF5 mapping source or the FF5 converter, and it builds a SLOT-KEYED sample bank
  // (`play::buildSnesSpcSlotBankForImport`) so `$DC`'s SRCN operand addresses the sample the game's own
  // loader put in that slot. The two variants share the reader (`decodeFf6SpcToFf7`), which probes which
  // one the snapshot holds and applies that variant's command table, opcode meanings and tempo law.
  bool openV4Spc(std::vector<std::uint8_t>& bytes, QString* error, const QString& label, bool fromRom);

  // THE FF4 `.spc` ROUTE (docs/108): one snapshot, decoded from its own ARAM, with its sample bank built
  // from the driver's loaded-sample record table at ARAM $1F00 (`play::buildFf4SpcBankForImport`).
  // Separate from `openV4Spc` for the same reason that one is separate from the FF5 path: three drivers,
  // three decoders, three bank sources. This is the route the user's "individual SPC files" request
  // needs, because FF4 was the one family whose lone snapshot was still refused.
  bool openFf4Spc(std::vector<std::uint8_t>& bytes, QString* error, const QString& label, bool fromRom);

  // THE N-SPC ROUTE (docs/132): ActRaiser / ActRaiser 2 / Super Mario World snapshots. The document
  // is the source-byte model (`SourceDriver::NinSnes`); playback bridges at load time through
  // `ninspcToAkao`, and the default output target is the matching N-SPC writer (the user's ruling).
  bool openNinSpcSpc(std::vector<std::uint8_t>& bytes, QString* error, const QString& label,
                     bool fromRom);

  // THE SUZUKI ROUTE (docs/134): Seiken Densetsu 3 / Super Mario RPG snapshots. Same shape as
  // the N-SPC route: the document is the source-byte model (`SourceDriver::SuzukiSnes`),
  // playback bridges at load time through `suzukiToAkao`, and the default output target is the
  // same-id pending stub (`sd3`/`smrpg`) until the Phase C native writers land.
  bool openSuzukiSpc(std::vector<std::uint8_t>& bytes, QString* error, const QString& label,
                     bool fromRom);
  bool openLufiaSpc(std::vector<std::uint8_t>& bytes, QString* error, const QString& label,
                    bool fromRom);
  // MEGA MAN X2 (docs/237): Capcom SNES "V3" snapshots, the same shape as the Lufia route.
  bool openMmx2Spc(std::vector<std::uint8_t>& bytes, QString* error, const QString& label,
                   bool fromRom);
  // MEGA MAN X (docs/238): the same V3 engine at its earlier addresses.
  bool openMmx1Spc(std::vector<std::uint8_t>& bytes, QString* error, const QString& label,
                   bool fromRom);
  // KONAMI SNES V1-V6 (docs/252): Contra III / Dracula X snapshots.
  bool openKonamiSnesSpc(std::vector<std::uint8_t>& bytes, QString* error, const QString& label,
                         bool fromRom = false);
  // SNESMOD (docs/254): Impulse Tracker modules converted into S-DSP SPCs.
  bool openSnesModSpc(std::vector<std::uint8_t>& bytes, QString* error, const QString& label,
                      bool fromRom = false);

  // WHAT THE LAST FF5 IMPORT ACTUALLY LOADED, as printable lines.
  //
  // The FF4 and NES imports both have a report for exactly this reason (`snesImportReport`,
  // `nesImportReport`): a script cannot see the piano roll, so "did a song load, and does it have
  // plausible content" has to be readable from stdout or it is not checkable at all. The per-track
  // NOTE/TIE/REST split is printed rather than a note count alone because the decoder records every
  // walked note event — comparing against notes alone looks like a large loss that is really a
  // category difference, a mistake this session has already made twice.
  [[nodiscard]] std::vector<std::string> spcImportReport() const;
  // The label the title bar shows for the loaded song, so a check can assert identity rather than
  // infer it from the absence of an error.
  //
  // PREFERS THE SONG'S OWN NAME over the path. An FF5 ROM song is chosen from a generated table and has
  // NO file of its own, so a path-derived label showed the ROM's filename for every song in it -- the
  // user could not tell which one was loaded. `songDisplayTitle_` carries the table's title (or the
  // `.spc`'s embedded title) and the path remains the fallback for anything without one.
  [[nodiscard]] std::string currentSongLabel() const {
    return songDisplayTitle_.empty() ? songPath_.toStdString() : songDisplayTitle_;
  }
  // THE TITLE A PSF/SPC TAG CARRIES WHEN THE USER DID NOT TYPE ONE: the song's NAME, not the path it was
  // opened from. A headless load has no display title, so `currentSongLabel()` is the whole path and the
  // exported SPC's ID666 title became "C:/AI_Work/Akao_Sequencer/FF7PS" (measured by VGMTrans, which named
  // its output files after it). A label that looks like a path is reduced to its stem - the same rule the
  // Export dialog's default title follows - and a song-list label keeps its "[source] " prefix stripped
  // later, exactly as before.
  [[nodiscard]] QString exportTitleFallback() const {
    QString label = QString::fromStdString(currentSongLabel());
    if (label.startsWith(QLatin1Char('['))) {
      const int close = label.indexOf(QStringLiteral("] "));
      if (close > 0) label = label.mid(close + 2);
    }
    if (label.contains(QLatin1Char('/')) || label.contains(QLatin1Char('\\'))) {
      label = QFileInfo(label).completeBaseName();
    }
    return label;
  }
  // Decode and load one song from the open ROM. With `autoMap` true the mapping modal is SKIPPED and the
  // scorer's own suggestions are used instead - which is both what a script needs and a useful
  // behaviour in its own right ("stop asking, use your best guess"). With it false this behaves exactly
  // as a click on the song row does, modal and all.
  bool openSnesSongForCheck(int songIndex, bool autoMap, QString* error, bool replaceBank = false);
  // SET BY THE CHECK ENTRY POINT so `--replace-bank` actually reaches the bank builder on the FF5 route.
  // The mapping modal is the only other thing that sets the replace choice, and it does not open when
  // `snesAutoMap_` is set -- so without this a scripted FF5 import asked for the FF5 bank and played the
  // FF7 one, leaving the builder reachable from no script at all.
  bool snesForceReplaceBank_ = false;
  // How many songs the open ROM offers, and a printable account of the last import: the song, its shape,
  // and the instrument mapping the scorer chose with the name and reason behind each row. Printed rather
  // than inferred from an image, because "which sample did it pick, and why" is the whole question the
  // mapping feature exists to answer.
  [[nodiscard]] std::size_t snesSongCount() const { return snesSongs_.size(); }
  [[nodiscard]] std::vector<std::string> snesImportReport() const;

  // THE TRACK ROWS' NAMES, as a text report. `ArrangementView::instrumentNameReport()` existed with no
  // caller, which is why the user's "the track list is still showing FF7 samples" had no check that could
  // catch it; this wires it into `--report` so the names can be read headlessly.
  [[nodiscard]] std::vector<std::string> trackNameReport() const;

  // ---- THE NES SIDE OF THE SAME SEAM (docs/40) ----------------------------------------------------
  //
  // The FF1/2/3 import is reachable through the file dialog and nothing else, which is exactly the
  // untested seam the SNES entry points above exist to close. `openNesRomForCheck` runs the SAME
  // pieces a click runs — identify the image by its driver's own tables, decode the song, synthesize
  // the voice bank, hand both to the player — and returns the outcome instead of a status message.
  // `askAboutMapping` IS THE ORDER OF THE TWO MODALS. The user: *"the mapping pops up AFTER the song list is
  // displayed, it should be the other way around"* — the ROM is opened by importing its first song so
  // something is playing, and that import was raising the mapper for a song the user had not chosen yet, while
  // the picker came afterwards. Opening a ROM therefore asks NOTHING, and the picker's own choice asks.
  bool openNesRomForCheck(const std::filesystem::path& romPath, int songIndex, QString* error,
                          bool askAboutMapping = true);
  // How many songs the open NES image holds, and which driver id it identified as ("ff1"/"ff2"/"ff3").
  [[nodiscard]] int nesSongCount() const { return nesRomProbe_.songCount; }
  [[nodiscard]] std::string nesDriverId() const { return driverId_; }
  // The ROM's own name for a song (docs/41, `nes_song_names.h`) — an empty string when the open image
  // is not a NES one or the number is past its table. A picker row and the status bar label a song
  // with this: the ROM stores no titles, so the table is research rather than a lookup.
  [[nodiscard]] std::string nesSongTitle(int song) const;
  // The landed NES sequence, for the checks that must measure what the import actually produced. Note
  // COUNTS are the unit-free figure: FF2's tick law is tempo-driven (registry `NesTickLaw::TempoBpm`),
  // so its ticks cannot be compared with a frame-based reference walk, while a note count can.
  [[nodiscard]] const akseq::codec::akao::Sequence& nesSequence() const { return nesSequence_; }
  // THE MAPPING MODAL IS ASKED ONCE PER IMPORT - checked through the USER path, not the headless one.
  //
  // `openSnesSongForCheck` clears the remembered mapping itself, so it can never reproduce the latch the
  // user hit; this drives `openSnesSong` twice, plants what pressing "Apply Mapping" leaves behind after
  // the first import, and counts how many times the mapping step decided to ASK. The modal cannot be
  // exec()d from a script, so the probe records the ask instead of showing the dialog - which is exactly
  // the fact under test. Two asks for two imports and no leaked mapping is the pass.
  [[nodiscard]] std::vector<std::string> snesMappingLatchReport();
  // EVERY INPUT DRIVER -> EVERY OUTPUT DRIVER: the headless matrix (`--selftest-mapping-matrix`). Loads one
  // representative fixture per input family, then for each registered output driver sets it in force and
  // records whether the modal was built and applied, or the resolver's NAMED refusal. This is the evidence
  // for the user's "EVERY ONE" - the resolver test proves the target libraries, this proves the PAIRS.
  [[nodiscard]] std::vector<std::string> mappingMatrixReport();
  // THE NES IMPORT ACROSS TWO ENGINES. The user's report — "when an NES song is imported the instrument
  // list doesn't get purged and replaced before hand properly" — is about the ORDER of two loads, so this
  // loads a song from another driver first and then re-imports the NES song through the same entry point
  // the FC/NES picker uses. A single fresh import cannot reproduce it, which is why the existing fresh-load
  // checks were all green while the pane showed FF7 names. Needs `--nes-rom`.
  [[nodiscard]] std::vector<std::string> nesImportSelfTest();

  // ---- THE NINTENDO 64 FAMILY (docs/165-170, 2026-11-09) --------------------------------------------
  //
  // The N64 source is a ROM or an extracted set, and NEITHER is what the registered `n64` driver reads: a
  // loader builds the family's SET IMAGE first (`ui/n64_preview.h`'s `loadN64SetFromPath`), then the driver
  // imports the chosen song of it (`ImportOptions::sourceSlot`, the member-selection field added for this
  // family). The interactive open (`openN64Rom`) installs the set and raises the picker WITHOUT importing
  // anything - the other input drivers' open routes leave the loaded song alone until a row is accepted - and
  // the picker's accept and a Song List click both land in `openN64Song`. The `ForCheck` twin imports a
  // member directly and returns the outcome instead of a status message, so a script cannot pass on a path
  // the user does not take (AGENTS.md section 5's wiring rule).
  void openN64Rom(const std::filesystem::path& romOrSetPath);
  bool openN64Song(int songIndex, QString* error = nullptr);
  bool openN64FileForCheck(const std::filesystem::path& path, int songIndex, QString* error);
  // FACTOR 5 MUSYX (Rogue Squadron N64): a raw cartridge input sharing the N64 catalogue/transport.
  // The source keeps the ROM bytes and the driver's two-tab catalogue; a row imports through the
  // registered n64musyx driver, not the EAD set loader.
  void openN64MusyxRom(std::vector<std::uint8_t>&& bytes, const std::filesystem::path& path);
  bool openN64MusyxRow(int sourceSlot, bool soundEffect, int songIndex, int sfxRow, QString* error);
  // ---- GAMECUBE / WII JAUDIO (2026-11-14, docs/194/195) --------------------------------------------
  // The family's whole input is a loader-built `GCJ1` set image (the N64 SetImage precedent). The Open picker
  // accepts an extracted GameCube tree or a `.gcset` file; this route builds/serialises the set, lists the
  // registered `gc` driver's catalogue (the set's own document names), imports the chosen member hub-first
  // (the funnel adopts the driver's hubScore) and plays it through the declared GC DSP / running PS1 SPU
  // fallback, with the source-encoded samples baked to PSX ADPCM for that fallback. The `ForCheck` twin runs
  // the SAME body and returns the outcome instead of a status message (AGENTS.md section 5's wiring rule).
  bool openGcFileForCheck(const std::filesystem::path& path, int songIndex, QString* error);
  [[nodiscard]] int gcActiveSongIndex() const { return gcActiveSongIndex_; }
  // The GC DSP engine's declared-vs-running facts for a check: same shape as the other engine
  // reports, so a script reads one vocabulary. Added when the engine landed (2026-11-14).
  [[nodiscard]] QString gcEngineReportForCheck() const;
  // THE SAMPLES TAB'S AUDITION, CHECKED IN THE SHIPPED BINARY (docs/194 §194.11 item 5): calls the SAME
  // `auditionNativeSample` the keyboard strip emits into, then reports whether the sandbox renderer is playing
  // and its rendered peak (a peak of 0 would be a silent audition that `playing` alone would pass).
  [[nodiscard]] bool auditionNativeSampleForCheck(int index, int key, std::string* report);
  // THE SONG-LIST MODAL'S "OPEN GROUP" BUTTON, PRESSED BY A CHECK (2026-12-06): builds the modal the shell
  // builds for a GameCube/Wii set, clicks its real button and runs the same accept branch, then reports what
  // the session holds. Defined in `wii_group_open.cpp` with the rest of the channel-group open.
  bool clickOpenGroupForCheck(QString* report);
  // THE RECENT ENTRY RESTORE, PRESSED (2026-12-07): opens the set, presses the modal's real Open Group
  // button, verifies the entry that lands in the recents record carries the group fact through a real
  // formatSettings/parseSettings round-trip, then invokes `openRecentSongEntry` — the function the
  // File > Open Recent > Songs menu calls — and requires the consolidated group to be what came back.
  bool reopenRecentGroupForCheck(QString* report);
  // CLICK A RECENT ENTRY THE WAY THE MENU DOES (2026-12-07, the duplicated SEQ_STAFFROLL report): reads
  // the entries from the active settings file (`AKSEQ_SETTINGS_FILE` names a private copy for a check
  // run), runs `openRecentSongEntry` on entry N, and reports what the session holds afterwards — title,
  // driver, hub track count. This is the seam that can answer "what does clicking this row actually do".
  QString recentClickForCheck(int index);
  // The comma-list form (`--recent-click 3,2`): each entry is clicked in order, so a check can reach
  // the state the user's report describes — the second click with the first entry's document loaded.
  QString recentClickListForCheck(const QString& list);
  // THE COLLIDING-LABEL MENU, PRINTED (2026-12-07): seeds two entries whose labels are identical across
  // two sources (the FF6 staff roll and the MM9 staff-roll group), rebuilds the REAL menu, and returns
  // its row texts. The check passes only when the rows are distinguishable; the session's own list is
  // restored before returning.
  QString recentMenuLabelReportForCheck();
  [[nodiscard]] std::vector<std::string> gcSongTitles() const { return gcSongTitles_; }
  [[nodiscard]] std::vector<std::string> gcImportReport() const { return gcImportReport_; }
  // ONE SOUND EFFECT OF THE OPENED SET, like a music row (docs/167 §167.7 rule 2: an effect row decodes to
  // the same `ImportedSong` a song does, so the session cannot tell them apart). `sfxIndex` is the row's
  // position in `n64SfxRows_`; the decode itself is N7b's `decodeN64SoundEffect`.
  bool openN64SoundEffect(int sfxIndex, QString* error = nullptr);
  // WHICH MEMBER THE HEADLESS OPEN SEAM IMPORTS FIRST: the first MUSIC member of the open set (SM64 member
  // 1; a Zelda64 `.prg` blob is skipped by name, and a ROM-located set — whose names are all `seq_<n>.aseq` —
  // is probed with the ABI's own walker for the first member that decodes to notes). -1 only for an empty
  // set. The INTERACTIVE open no longer uses this: it raises the picker and imports nothing until the user
  // accepts a row (parity with the other input drivers, user report 2026-11-11).
  [[nodiscard]] int defaultN64SongMember() const;
  // How many songs the opened set offers, which one the session imported, and their titles.
  [[nodiscard]] std::size_t n64SongCount() const { return n64Songs_.size(); }
  [[nodiscard]] int n64ActiveSongIndex() const { return activeN64SongIndex_; }
  [[nodiscard]] std::vector<std::string> n64SongTitles() const;
  // EACH ROW'S SECONDARY TEXT: the sequence blob's own name/id ("seq_103.aseq") when the row's title is the
  // song name a companion USF rip attached. Empty string for a row whose title already IS the blob name, so
  // the list shows one line for an untitled set and two fields for a titled one (user report 2026-11-12).
  [[nodiscard]] std::vector<std::string> n64SongSubtitles() const;
  // WHAT THE LAST N64 IMPORT ACTUALLY LOADED, as printable lines (the `snesImportReport`/`nesImportReport`
  // shape): the driver's own report, the set/bank identity and the model counts.
  [[nodiscard]] std::vector<std::string> n64ImportReport() const { return n64ImportReport_; }
  [[nodiscard]] std::string n64DriverIdForCheck() const { return driverId_; }
  // THE N64 OPEN ROUTE, HEADLESS. Drives the SAME `openN64FileForCheck` the Open picker's route reaches, on
  // whatever the `AKSEQ_N64_DIR` fixture root names (an SM64 `.z64`, an extracted OoT set directory, or a
  // Zelda64 ROM whose locator this build may or may not have yet), and reports the numbers a screenshot
  // cannot see: the located song count, the imported song's tracks/notes, the bank label or its named
  // degraded reason, and the source identity. A line containing FAIL makes `--selftest-n64` exit non-zero;
  // an absent fixture is reported as SKIP, never as a pass.
  [[nodiscard]] std::vector<std::string> n64ImportSelfTest();
  // THE SONG LIST'S OWN PREVIEW, FOR EACH DRIVER THAT HAS A DOCUMENT SET. The user's report - "FF8 and
  // FF9 music previewing in the song list in the sidebar and open modals are not previewing music" - is
  // about `previewPlaySong`, the one function both surfaces reach. This drives the SHIPPING function (not
  // a copy of it) on one FF7, one FF8 and one FF9 document, and reports the sandbox Playback's play count
  // together with the peak sample RENDERED from the preview. The peak is the half a "<playing> flag" check
  // cannot see: the reported state was a preview that claimed nothing was playing because the FF7 decoder
  // refused the image, and any fix that reached `playSandbox` with a bank resolving to silence would look
  // identical to a working one without it.
  //
  // THE RENDER RATE IS THE OTHER HALF, and it is checked against the engine's output rate rather than a
  // constant: a preview Player built for 48000 while the device plays 44100 is audible and plays 8.84 %
  // slow and flat, which no silence check and no screenshot can see (reported 2026-10-18).
  [[nodiscard]] std::vector<std::string> songListPreviewSelfTest();

  // THE PLAYSTATION NON-AKAO IMPORTS, THROUGH THE REAL OPEN PATH (2026-10-20, docs/100-105). Opens one
  // FF5 PSX / FF6 PSX / Chrono Trigger PSX / FF1 Origins document with the same `openSong` a Song List
  // click uses and reports, per family, the source driver id, the model's tracks/notes, whether the
  // song's own sample bank was installed, and the output target the session resolved (ff9 by default).
  // A line containing FAIL makes `--selftest-psx` exit non-zero; absent fixtures are reported as SKIP.
  [[nodiscard]] std::vector<std::string> psxImportSelfTest();

  // ONE FILE, AND ONLY THE SAMPLES IT ENCLOSES (docs/108). The user's request: "start supporting
  // individual SPC files PSF files? (without psflibs) ... individual SPCs and PSFs will only take the
  // sample libraries from those files." This drives the SHIPPING load paths (`openSpc` for a lone FF4
  // snapshot, `openSong` for a self-contained PSF and for a PSF whose `_lib` names a sibling that is not
  // there) and asserts, per case: the song loaded, the sample bank was built from the file, and the
  // status bar carries the enclosed-samples notice. A case whose fixture is absent reports SKIP; a line
  // containing FAIL makes `--selftest-individual` exit non-zero.
  [[nodiscard]] std::vector<std::string> individualFileSelfTest();
  // THE NOTICE'S WIRING, READABLE WITHOUT A SCREEN: the sentence the status bar is showing for the
  // loaded document, or an empty string when the document did not come from a single enclosed file.
  [[nodiscard]] QString enclosedSamplesNoticeText() const;

  // =============================================================================================
  // THE MUSIC / SOUND EFFECTS TABS AND THE ISO SOURCE (docs/124, 2026-10-22)
  // =============================================================================================
  //
  // THE TAB CHECK, and it drives the SHIPPING WIDGETS: it opens a retail NES ROM and a retail SNES ROM
  // through the same entry points a user's Open click uses, then finds each surface's real QTabBar and
  // switches tabs through it - the signal path a click fires - asserting that the active kind, the
  // selected catalogue row, the per-tab row memory and the list counts all agree. A tab that exists but
  // does not swap the catalogue would pass a core test and fail a user; this is the check for that.
  // Absent fixtures report SKIP (main exits 3), never a silent pass.
  [[nodiscard]] std::vector<std::string> songTabsSelfTest();
  // THE `.8CT` PROJECT ROUND-TRIP, drivable without a file picker: build a small in-memory session project,
  // save it under scratch/, reopen it, and assert the model, the embedded SoundFont blob and the file report.
  // A project file that only passes its core ctest has not proved the session fields travel; this does.
  [[nodiscard]] std::vector<std::string> projectSelfTest();
  [[nodiscard]] std::vector<std::string> recoverySelfTest();
  [[nodiscard]] std::vector<std::string> loadingProgressSelfTest(const QString& screenshotPath = {});
  // THE ISO SOURCE, drivable without the file picker: scan the image, report what it found, and open a
  // catalogue row through `openIsoSong`. `row` is the row WITHIN the kind's tab (0-based), which is what
  // `--iso-song N` / `--iso-sfx N` mean to a user reading the list. Non-FF7/malformed images refuse with
  // the core's own sentence; the caller prints it.
  bool openIsoDiscForCheck(const std::filesystem::path& discPath, QString* error);
  bool openIsoRowForCheck(akseq::collection::SongKind kind, int row, QString* error);
  [[nodiscard]] std::size_t isoMusicCount() const;
  [[nodiscard]] std::size_t isoEffectCount() const;
  [[nodiscard]] std::string isoScanDetail() const {
    return sntpIsoScan_.isSntp ? sntpIsoScan_.detail : isoScan_.detail;
  }
  // The source driver an open disc resolves to. FF7 discs stamp `ff7`; an SNTp disc stamps its game id
  // (`ctpsx` / `ff6psx`), which is what the PSX import and the name join key on.
  [[nodiscard]] std::string isoDriverId() const {
    if (!sntpIsoScan_.isSntp) return "ff7";
    return sntpIsoScan_.game.empty() ? std::string("ctpsx") : sntpIsoScan_.game;
  }
  // THE CARTRIDGE EFFECT ROWS, reachable from a script and addressed by the row a user SEES (docs/124
  // W2/W3). The row is mapped to the catalogue's own `sourceIndex` before the decode: an effect index is
  // the family's handle, not the tab position (FF4's first row is index 1, so passing the row straight
  // through refused `--snes-sfx 0` with "no sound effect with index 0").
  bool openNesSoundEffectForCheck(int effectRow, QString* error);
  bool openSnesSoundEffectForCheck(int effectRow, QString* error);
  // How many sound-effect rows the open cartridge's catalogue offers; -1 when no cartridge with that
  // family is open. Used by the tab check's report so a zero is stated rather than inferred.
  [[nodiscard]] int nesSoundEffectCount() const {
    return isNesRomOpen() ? static_cast<int>(akseq::codec::nes::listNesSoundEffects(romBytes_).size())
                          : -1;
  }
  [[nodiscard]] int snesSoundEffectCount() const;
  // The bank the last SNES import/effect is playing through, as the builder described it (docs/127 §8).
  // The CLI prints it after `--snes-sfx` so the resident-SFX bank is evidenced on the shipped path, not
  // only in tests.
  [[nodiscard]] std::string snesBankDetail() const { return snesBankDetail_; }
  // EXPORT EVERY DETECTED SOUND EFFECT OF THE OPEN SNES ROM AS A STANDALONE .spc (2026-10-22, docs/128
  // follow-up). The user, after the noise fix: "as a scratch tester are you able to export the detected FF4
  // sound effects into a folder and make them all SPC? then we can test them in a hardware accurate
  // emulator." This decodes each effect through the SAME driver entry the Effects tab uses, writes it into
  // the app's supplied reference snapshot with the SNES writer, and (for the drivers this build can
  // re-import) re-decodes the written file to prove it carries the effect. Files go to `outDir` as
  // `<driver>_sfx_<NNN>.spc` plus a `manifest.tsv`; the returned lines are the per-effect report (a line
  // beginning "FAIL" is a real failure, a "note" line an honest limitation such as a dropped event).
  [[nodiscard]] std::vector<std::string> exportSnesSoundEffects(const std::filesystem::path& outDir);

  // MOVING AND REMEMBERING EVERY DIVIDER. The user: *"I am wondering if we can turn on moving of the divider
  // for the track list pane and keep it persistent? all dividers need to be persistent."* Movement is
  // measured rather than assumed - each handle is driven with `QSplitter::moveSplitter` and the pane sizes
  // are compared before and after - and so is the record-then-apply round trip that persistence IS, because
  // the drag handler deliberately records only while a mouse button is held, which no script can do.
  [[nodiscard]] std::vector<std::string> dividerSelfTest();
  // THE BANK MUST SURVIVE AN EDIT. The user's report: "when replacing soundbank, the music plays back,
  // but the sample banks all disappear if I change the reverb mode in the Song Info tab". A reverb change
  // is a model change, and `applyModelChange` rebuilds the Player - which re-read the FF7 bank out of the
  // image unless the override was handed back. This drives the SHIPPING reverb handler (the same
  // `applyReverbPreset` the dialog's accept path calls), then reads the bank the Player actually holds,
  // and returns the before/after transcript. A check that only asked the model whether the preset changed
  // would pass on the broken build, which is exactly the mistake AGENTS.md 5 records.
  [[nodiscard]] std::vector<std::string> snesReverbBankSelfTest();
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

  // ---- THE HEX VIEWER'S CHECKS (docs/89) -------------------------------------------------------
  //
  // The user's request: a hex viewer "to see the details of an SPC or PSF", in the MML tab, with "real time
  // changes" and click explanations. Every half of that is checkable without a mouse, and it has to be: a hex
  // grid that paints the WRONG byte's explanation looks exactly like one that paints the right one, so the
  // check reads the pane back through the same accessors the UI fills.
  //
  // `hexSelfTest` loads the FF7 PSF fixture (and the FF5 `.spc` fixture when present) through the SHIPPING
  // load paths, then asserts: the source list the pane offers, that a click on a known event byte names that
  // event's opcode (by hex), that the PSF container's magic/title explain themselves, that the SPC's header
  // and S-DSP registers explain themselves and that its FF5 ARAM events resolve at their ARAM addresses,
  // that the sequence document accounts for every event byte, that a model edit rebuilds the document (the
  // "real time" half), and that the live spans at an event's tick are exactly that event's bytes.
  // Any FAIL line makes the flag exit non-zero; a missing fixture reports SKIPPED (exit 3, never a pass).
  [[nodiscard]] std::vector<std::string> hexSelfTest(const QString& fixtureDir, const QString& spcPath);
  // One line per offered source plus the grid's own state, printed by `--report`.
  [[nodiscard]] std::vector<std::string> hexReport() const;
  // The check/screenshot seam: choose a source row and a byte exactly as a user's click would, in the same
  // order the UI does it (source first, then the byte).
  void showHexSelectionForCheck(int sourceIndex, std::int64_t offset);
  // The screenshot convenience: select the first note's opcode byte in the sequence document (or byte 0 of the
  // first offered source when the loaded song has no sequence source), so a photograph of the tab always has a
  // real explanation in the pane and a real highlighted byte in the grid.
  void showFirstNoteHexByteForCheck();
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
  // THE EDIT-TIME AUDIO SEAM (the user, 2026-11-08: "when a note or an effect is changed the entire song
  // clicks"). Every model edit reloads the Player, and the defect is what that reload does to the STREAM —
  // which no flag-reading check can see. This one runs the device callback itself through
  // `Playback::debugAttachSimulatedDevice`, keeps the PCM across a real note edit, and reports the numbers a
  // listener would hear: how long the stream stopped, how loud the sample was that got cut, and whether the
  // music continued afterwards. It fails on the pre-fix build and passes on the seamless reload.
  [[nodiscard]] std::vector<std::string> editAudioSelfTest();
  void seekTo(std::int32_t tick);

  // --- editing (Q4) -------------------------------------------------------------------------
  // Every one of these goes through the core's own edit API and then through `applyModelChange`,
  // which is the single place that rebuilds the Player and re-commits the undo stack. That is what
  // stops one edit path from losing the undo record or the playback position while another keeps it.
  void deleteSelectedNote();
  void deleteSelectedNotes();
  void selectAllNotes();
  void selectNoNotes();
  // True when this document's model carries its SOURCE driver's own bytes (imported NES / N-SPC / Suzuki song).
  // Those documents are editable through the `edit/source_notes` model-field primitives - the owner's ruling,
  // 2026-11-07: imported music is always editable as the output music; the source image is only the anchor.
  [[nodiscard]] bool isSourceByteDocument() const;
  // A NES import is CONVERTED into an AKAO-shaped model: the events are AKAO bytes the player can read, but
  // their `offset` fields are not addresses in a byte stream the editor can splice (deleting by offset fails
  // with "size underflow", and inserting by offset does not stay). Edits on this document therefore go through
  // MODEL-FIELD primitives, which is the same ruling as the source-byte documents (docs/158).
  [[nodiscard]] bool isNesConvertedDocument() const;
  void sourceMoveSelectedNotes(int deltaKey, std::int32_t deltaTicks);
  void sourceDeleteSelectedNotes();
  void sourceInsertNoteAtSelection();
  void sourceTransposeSelection(int semitones, bool wholeSong);
  // Move EVERY note in the piano roll's current multi-selection by the same distance, as ONE undo step.
  // The view reports deltas and not a target tick: a selection has no single target, and the view's axis is
  // the UNROLLED timeline while the model's ticks are not. A dry run on a copy runs first, so a refusal
  // leaves the song untouched - a half-applied group move would be worse than no move at all.
  void moveSelectedNotes(int deltaKey, std::int32_t deltaTicks);
  void resizeSelectedNotesLength(int deltaTicks);
  void resizeSelectedNotesStart(std::int32_t deltaStartTicks);
  void changeSelectedNotesInstrument(int program);
  [[nodiscard]] std::size_t resolveModelEventIndex(int track, std::size_t rollEventIndex) const;
  // THE TICK A ROLL GESTURE NAMES, EXPRESSED ON THE MODEL (2026-11-21). A roll index and a roll tick live in
  // the PLAYER's space when the view is a bridged or loop-unrolled document, so a gesture that reaches a core
  // primitive taking a model tick (duplicate, split, effect insert) must translate: the resolved model event's
  // own tick, moved by the DISTANCE the gesture crossed in the view. Returns -1 when the note cannot be
  // resolved (a bridged note the bridge did not bind), which the caller must treat as a refusal.
  [[nodiscard]] std::int32_t modelTickForRollGesture(int track, std::size_t rollEventIndex,
                                                     std::int32_t rollTick) const;
  struct TrackAuditionState {
    int program = 0;
    int volume = 127;
    int expression = 127;
    int pan = 64;
    int reverbType = 0;
    int transpose = 0;
    int tuning = 0;
  };
  [[nodiscard]] TrackAuditionState auditionStateForTrack(int track) const;
  void insertNoteAtSelection();
  void transposeSelection(int semitones, bool wholeSong);
  void undoEdit();
  void redoEdit();
  void applyModelChange(const char* label);
  // THE EFFECT RACK'S NODE EDITS (2026-10-20): one call for a move, a delete or an operand write from a rack
  // page. It resolves the request's source offsets against the MODEL sequence (the rack pages are built from
  // the loop-expanded view), applies the core's control-event primitive, and commits through
  // `applyModelChange` so undo and the Player rebuild happen exactly as for every other edit.
  bool applyRackNodeEdit(const akseq::ui::RackNodeEdit& edit);
  // The same as above, for a LENGTH-CHANGING edit: the shifts record how every later byte moved, and they have
  // to travel with the undo state or a later export reads preserved source bytes from the wrong address.
  void applyModelChange(const char* label, std::vector<akseq::edit::Shift> shifts);
  void refreshEditActions();
  void syncLoopControls();
  void setLoopEnabled(bool on);
  // The import/export operations behind the HUD buttons. Each is one call into `io_dialogs`, which owns
  // the file dialog and the core invocation; these only decide what to pass and what to report.
  //
  // THE MIDI ROUTE IS A PATH IN (2026-11-04): File > Import MIDI and File > Open Project were folded into
  // the Open modal's File card, whose picker already chose the file, so the routes take what it chose.
  // With no song loaded the import BECOMES the session — the user picked the output driver in the modal's
  // picker, and that choice names the fresh session's system the way the New Song dialog's does.
  void importMidiFromOpen(const QString& path);
  // THE CATALOGUE A MIDI IMPORT RESOLVES THE FILE'S GM PROGRAMS THROUGH (docs/160 §160.2), decided in this
  // order: a loaded SoundFont sound library; the output driver's OWN program-indexed instrument catalogue
  // (`instruments/ff7.instruments.json` for FF7 — the user's "the imported MIDI should be trying to use
  // those if they exist"); the session's instrument list when it declares GM patches; and the standard GM
  // numbering otherwise. The chain exists because a bare launch has NO instrument list at all, which is
  // why the import used to write the file's raw GM numbers as programs. `label` receives the English
  // diagnostic name the modal note and the conversion report print (it may be null).
  [[nodiscard]] akseq::config::InstrumentModel midiPatchCatalogueModel(
      const std::string& targetDriverId, QString* label) const;
  // THE ADOPTION STEP `importMidiFromOpen` AND `importMidiForCheck` SHARE. `ui::importMidi` (the dialog
  // body) has already put the converted sequence into `seq_`; this takes the rest of the session from the
  // old song to the imported one: the report, the IT velocity side table, the document/undo/selection/
  // playhead resets, the Player rebuild, and the view refresh. One body, so the headless check and the
  // card route cannot drift apart — the defect this fixed was in exactly this half (docs/153 §153.11h).
  void adoptImportedMidi(akseq::edit::NoteVelocities velocities, std::vector<std::string> report,
                         std::vector<std::string> applied, bool keepSessionBank = true);
  // Import a SoundFont as the session's SOUND LIBRARY (docs/153 §153.7): its editable catalog feeds the
  // MIDI import's GM patch matching, and the full file is kept for the `.8CT` project later.
  void onImportSoundFont();
  // `.8CT` project v1 (docs/155): save the session as a self-contained project, or open one. The core
  // container lives in `akseq::project`; these handlers decide what session state travels in it.
  // Opening a project is a PATH IN (2026-11-04): the card's `.8ct` dispatch replaced the old bare-picker
  // menu entry, and it is exactly the post-picker body that entry ran.
  void openProjectAt(const QString& path);
  void onSaveProject();
  void onSaveProjectAs();
  // THE SAME TWO PATHS WITHOUT A FILE DIALOG, so `--selftest-project` can exercise what the menu does: the
  // session->project assembly (including the HUB0 regeneration) and the project->session adoption.
  [[nodiscard]] akseq::project::Project sessionProject() const;
  [[nodiscard]] bool saveSessionProject(const QString& path, std::string* error,
                                        std::uint64_t* bytes = nullptr);
  [[nodiscard]] bool loadSessionProject(const QString& path, std::string* error,
                                        bool isRecovery = false);
  void onExportMidiSf2();
  // THE HUB-NATIVE PAIR (docs/205). `exportMidiSf2Pair` writes `<stem>.mid` and, when asked, `<stem>.sf2` from
  // the session's central hub document (falling back to the legacy sequence/model path only when the source
  // family has no hub projection at all, and saying so in the report). `onExportMidiSf2WithOptions` is the same
  // body the Export modal's MID/SF2 tab runs, save pickers included.
  [[nodiscard]] bool exportMidiSf2Pair(const QString& midiPath, const QString& sf2Path, bool includeSf2,
                                       const akseq::exporter::MidiSf2ExportOptions& options,
                                       std::vector<std::string>* report, std::string* error,
                                       const akseq::play::AkaoBank* bankOverride = nullptr,
                                       const akseq::codec::akao::Sequence* sequenceOverride = nullptr);
  void onExportMidiSf2WithOptions(const akseq::exporter::MidiSf2ExportOptions& options, bool includeSf2);
  // The session's stored preference as the exporter's option struct (settings.h's `midiSf2*` keys).
  [[nodiscard]] akseq::exporter::MidiSf2ExportOptions midiSf2ExportOptions() const;
  // THE PCM the hub's own samples decode to: the native GC/Wii material by index, or the bank row each hub
  // sample names. Rows are identified by `HubSample::id`, so the SF2 writer can never serve a zone a neighbour's
  // audio. `report` names whatever could not be decoded.
  [[nodiscard]] std::vector<akseq::sf2::Sf2PcmSample> hubPcmSamples(
      std::vector<std::string>* report, const akseq::hub::HubScore* score = nullptr,
      const akseq::play::AkaoBank* bankOverride = nullptr);
  // THE SAME TWO WRITES WITHOUT A FILE DIALOG (the `--export-psf` seam's pattern): `--export-mid-sf2
  // <stem>` calls this so a script — and the user's own verification — can read what the export actually
  // CONTAINS rather than trusting the dialog path. Writes `<stem>.mid` + `<stem>.sf2` from the hub.
  [[nodiscard]] bool exportMidiSf2ForCheck(const QString& stem, std::vector<std::string>* report,
                                           std::string* error);
  // THE HUB HALF OF THE SAME SEAM: write the session's adopted central document as HUB0 JSON. The MIDI/SF2
  // export is supposed to describe this document, so a verification script has to be able to read it.
  [[nodiscard]] bool exportHubForCheck(const QString& path, std::string* error);
  // THE SF2 HALF of both export paths: the native PCM for hub-first (GC/Wii) sessions — no PSX
  // intermediate — and the bank decode for everything else. See the definition beside
  // `exportMidiSf2ForCheck`.
  [[nodiscard]] bool writeSf2Half(const QString& path, const akseq::config::InstrumentModel& model,
                                  std::string* error,
                                  const akseq::play::AkaoBank* bankOverride = nullptr);
  // The model the generic MIDI/SF2 export describes: the song's own bank + the SOURCE driver's names and
  // GM assignments, never the FF7 target catalogue (that stays with the mapping modal). See the
  // definition, next to `onExportMidiSf2`.
  [[nodiscard]] akseq::config::InstrumentModel midiSf2ExportModel() const;
  // The modal supplies the render length and the fade; the File menu's own WAV entry passes the song's length
  // and no fade, which is what it did before the dialog existed.
  void onExportWav(double lengthSeconds = 0.0, double fadeSeconds = 0.0);
  void onExportPsf();
  void onExportManifest();
  // ---- THE PSF EXPORT'S TWO HALVES, SPLIT SO A SCRIPT CAN DRIVE THEM ------------------------------
  //
  // The user's report: "the PSF export still exports the FF7 samples even though we've replaced the
  // bank, and the reverb doesn't sound like it's on". Both are properties of the FILE, and neither could
  // be checked because the only way in was a file dialog. These are the same body the button runs.
  //
  // The host container: the loaded song's own file, or a real FF7 song when the import has none (a ROM
  // song's `songPath_` is a display name, not a path). Empty when nothing can serve as a host.
  [[nodiscard]] QString psfExportHost() const;
  // The bank rewrite the current load needs: non-empty only when this song plays through a bank the
  // image does not hold (Replace Soundbank), because that bank has to travel inside the exported file.
  // Non-const: it records what it spliced into `psfExportDetail_` for the check to print.
  [[nodiscard]] akseq::edit::ImageRewrite psfBankRewrite();
  // Export to a path the caller already has: the shipping body, without the dialog.
  bool exportPsfTo(const QString& hostPsf, const QString& outPath, QString* error);
  // THE PLUGIN-WRITER PATH (docs/83 §6): encode through the session's output driver and let
  // `driver::writePsf` build the container. Used for every output driver that is not FF7's host-image
  // writer; `driverId` is resolved through `driver::outputDriverById`.
  bool exportPsfWithOutputDriver(const QString& driverId, const QString& outPath, QString* error);
  // THE SPC-WRITER PATH (docs/87): the FF4/FF5/FF6 output drivers return a complete `.spc` file built on
  // the user's own unedited snapshot, so this writes the bytes as they are — no PSF container, no `_lib`.
  // The base is, in order: the loaded document's own snapshot when its game is the target, then the
  // remembered/chosen base (`--driver-base` or the Export dialog's file pick), then a file picker.
  bool exportSpcWithOutputDriver(const QString& driverId, const QString& outPath, QString* error);
  // THE SPC WRITER'S BASE, RESOLVED BEFORE THE SAVE PICKER (the user's reported two-dialog flow). True when a
  // usable base already exists - the loaded document's own `.spc` when its game is the target, or a base the
  // user/`--driver-base` chose earlier - and in that case NO dialog is shown. Otherwise asks for the base
  // FIRST (`io.title.driverBase`, the unedited snapshot the writer follows), remembers it in
  // `outputDriverBasePath_`, and returns true. False means the user cancelled the base picker: `error` stays
  // EMPTY then, per the io cancel convention, so the caller reports a cancel and never a failed export.
  // This is what makes the interactive route Export -> (maybe base) -> ONE save picker -> file written.
  bool ensureOutputDriverBase(const QString& driverId, QString* error);
  // THE EXPORT MODAL'S DRIVER-BASE ROW IS SEEDED BEFORE THE MODAL IS SHOWN (the user: "your exports for SPCs
  // are open dialogue boxes, not save as dialogue boxes"). The loaded document's own `.spc` - when its game is
  // the target - or a remembered/`--driver-base` base is put in the row, so pressing OK goes straight to the
  // Save As picker. The row's Browse button is the only OPEN picker, and it is the user's own click.
  void seedExportDialogDriverBase(ExportDialog& dialog);
  // The row's display label for the loaded snapshot: the `.spc` file name, or the song's own label for a
  // synthesised ROM snapshot. Empty when the load supplied no snapshot.
  [[nodiscard]] QString loadedSpcSnapshotBaseLabel() const;
  // THE SEQUENCE THE EXPORT WRITES. The export warning modal (the user's "consolidate the tracks as best
  // it can") may replace the model with a consolidated one before a SNES export; this is the one read the
  // writer does, so a consolidation cannot be chosen and then ignored.
  [[nodiscard]] const akseq::codec::akao::Sequence& exportSequence() const;
  // THE MODEL PREPARED FOR A NAMED EXPORT WRITER (docs/138 §4.6). The session's `exportSequence()` is prepared
  // for the SESSION's output target, but the export dialog can choose a different one; this returns the
  // bake/bridge model with the per-note velocity law re-applied for the writer that will actually run (the IT
  // writer gets the untransformed model plus the table, FFX gets the lane-stamped copy, every AKAO-shaped
  // writer gets the velocity MERGED into Volume/Expression - "summed to the volume when converted").
  [[nodiscard]] std::shared_ptr<const akseq::codec::akao::Sequence> exportSequenceForOutputTarget(
      const std::string& outputDriverId) const;
  [[nodiscard]] bool outputTargetConsolidationRequested() const;
  // WHAT THE HARDWARE-LIMIT MODAL SAID, and the merge report behind a consolidated export. The report names
  // every source track whose notes could not all be placed (docs/87 §3); the summary is the modal's own
  // sentence as `--report` evidence. Empty/last-export-absent before the first export.
  [[nodiscard]] const akseq::codec::akao::ConsolidateReport& lastConsolidationReport() const {
    return consolidationReport_;
  }
  [[nodiscard]] QString lastExportLimitSummary() const { return lastExportLimitSummary_; }
  // The user's own driver-base document, remembered across exports: an FF9 `.psf` (its 0xF0000 prefix is
  // the driver + boot patch), an FF8 `.psflib`, or a `.spc` snapshot for the SNES writers. Never shipped or
  // copied into a build.
  QString outputDriverBasePath_;
  // THE LOADED SNAPSHOT AS THE DRIVER BASE (docs/87 §1). When the document on screen is a real `.spc`, its
  // bytes ARE the unedited driver the exported file must follow — the loaded song has already supplied
  // what the writer needs, exactly as an FF9 document supplies its 0xF0000 prefix. `sourceSpcDriverId_`
  // says which game's snapshot it is; `sourceSpcFromRom_` records a synthesised FF5 image so the export can
  // say honestly that its player provenance is not a real dump.
  std::vector<std::uint8_t> sourceSpcBytes_;
  std::string sourceSpcDriverId_;
  bool sourceSpcFromRom_ = false;
  // The consolidated model the Export modal may put in force for one write (empty until then), and the
  // decision flag that says it was chosen.
  akseq::codec::akao::Sequence consolidatedExportSeq_;
  bool consolidationRequested_ = false;
  // The merge report behind that model, and the modal's own summary line, kept for `--report` so the promise
  // "notes that cannot be placed are reported" is a printed fact rather than a claim.
  akseq::codec::akao::ConsolidateReport consolidationReport_;
  QString lastExportLimitSummary_;
  // THE BUTTON'S OWN PATH: resolve the host, ask where it goes, then run `exportPsfTo`. Factored out of
  // the button's slot so the check below can drive the same path with the save picker pre-answered.
  bool exportPsfInteractive(QString* error);
  // Export headlessly and return printable lines. A line containing "FAIL" means no file was written.
  [[nodiscard]] std::vector<std::string> psfExportForCheck(const QString& outPath);
  // THE .it EXPORT, THROUGH THE BUTTON'S OWN FUNCTION (`--export-it`, command_line.h). It runs
  // `exportItModule`, the same body the Export dialog's module target calls, so a headless check covers the
  // route the shipped app uses - including the source driver the writer needs to calibrate a key-tracked
  // cutoff (docs/220 §6d). A line containing "FAIL" means no file was written.
  [[nodiscard]] std::vector<std::string> itExportForCheck(const QString& outPath);
  // THE SAME, THROUGH THE BUTTON'S PATH. `--export-psf` exercises the headless entry point, and that is
  // exactly how the dialog path kept a defect the headless path did not have ("the sequence at 0x0 is not
  // inside the song's own overlay"): the two used to be different bodies. This one answers the save
  // picker with `outPath` and runs `exportPsfInteractive`, so the user's path is checkable.
  //
  // A `|` in `outPath` answers a SECOND picker, the SPC driver-base one, with the text after it
  // (`"<out.spc>|<base.spc>"`): both check overrides are then set, so the interactive route runs end to end
  // and the lines it prints record WHICH PICKER IT ASKED FIRST. That order is the evidence for the fix - the
  // reported defect was a save picker followed by an OPEN picker.
  [[nodiscard]] std::vector<std::string> psfExportViaDialogForCheck(const QString& outPath);
  // THE USER'S SCENARIO 1 AS A CHECK (2026-10-19): an FF7 song opened under the FF4/FF5/FF6 driver, the
  // mapping modal's "Convert Original" answer applied through the SAME function the accept button calls,
  // then an SPC export through the SAME function the Export menu calls. For each SNES writer it prints the
  // bank actually playing (the FF7 library, its articulations and appended drum rows), the target bake
  // report, and what the written `.spc` re-decodes to with that driver's own decoder - so "the sound is
  // FF7's through the FF4 driver" and "the sequence plays back exactly as the sequencer" are measured, not
  // claimed. `outDir` must exist. Any line containing "FAIL" means the scenario is not fixed.
  [[nodiscard]] std::vector<std::string> convertSelfTest(const QString& outDir);
  [[nodiscard]] std::vector<std::string> adaptationSelfTest();
  // APPLY "CONVERT ORIGINAL" FOR THE SESSION'S TARGET WITHOUT THE MODAL, for `--convert-original` (the
  // headless/MCP seam): runs the same `convertLoadedSongToTarget` the modal's accept branch runs, then reports
  // the converted bank, its bake and its export expectations. Returns true when the source bank is in force.
  bool applyConvertOriginalForCheck(std::vector<std::string>* report);
  // THE ARRANGE HALF OF THE SAME MODAL ANSWER (`--arrange`). Returns whether the target palette was applied.
  bool applyArrangeForCheck(std::vector<std::string>* report);
  // THE MIDI IMPORT WITHOUT THE DIALOG, for `--import-midi` (the user's 2026-11-03 silent-import report had no
  // headless reproduction at all). Parses and converts the file with the modal's RECOMMENDED choices, then
  // adopts the result through the same function File > Import MIDI's adopt step uses. Appends the conversion
  // report and a `state:` block (bank, audio status, last tick, track/note counts) to `report`, so a check can
  // assert what the session ended up playing rather than only that the call returned. False with `error` set
  // when the file cannot be parsed or converted; the adoption itself reports through the same lines.
  bool importMidiForCheck(const QString& path, std::vector<std::string>* report, QString* error);
  // THE SONG INFO PANE'S RENDERED READBACK, for the output-driver gate (gate_song_info): the pane's
  // summary() — driver/currentDriver/chip/arch — plus the reverb card's effectCardReport(), one
  // block, so a gate can assert which machine the pane is describing without reaching into the
  // private widgets. Empty only if the pane does not exist (it always does after buildUi).
  [[nodiscard]] QString songInfoForCheck() const;
  // WHAT THE PLAYER IS ACTUALLY WALKING, as counts, for a check. `Playback::playbackSequence()` is the
  // prepared (baked / bridged / velocity-expanded) COPY the Player was built from; when nothing was prepared
  // the Player walks the editing model itself. This prints both, so a load that adopted ANOTHER document's
  // sequence is a number rather than an inference. It exists for the 2026-12-06 report: "if I change the
  // musical output driver while a song is playing, it takes the sequence from a previously loaded song".
  [[nodiscard]] QString playingSequenceReportForCheck() const;
  // THE CENTRAL-FORMAT PLAYBACK PLAN AS A CHECK (docs/189 P2e): the target-neutral plan an output driver's
  // engine will consume, built from the session document by the ONE family dispatch (hub::projectDocument ->
  // play::scheduleFromHub) and validated. The renderer does not consume it yet (docs/189 P1); this readback makes
  // the dispatch+plan run against a real document under a headless gate. Empty when there is no song.
  [[nodiscard]] QString hubPlanReportForCheck() const;
  // THE NATIVE S-DSP ENGINE'S SESSION PROBE (docs/189 P3c-3). Builds this session's target-neutral plan and
  // sounds it through `play::SdspEngine` from the `.spc` material captured at load — no PlayStation SPU in the
  // path. The LIVE audio path still uses the Player until the engine is wired into the callback; this readback
  // proves the whole route (snapshot ARAM -> DIR -> plan -> engine -> PCM) on a real document.
  [[nodiscard]] QString sdspEngineReportForCheck(int milliseconds = 250) const;
  // PREVIEW == SEQUENCER, MEASURED on real fixtures (2026-11-15, the user: "preview also doesn't play the same as
  // sequenced, they're supposed to be exactly the same except one is in its own sandbox" and "we shouldn't be making a
  // preview driver and an in-app-sequence driver"). For each fixture: open it as a SESSION, read the session engine's
  // own build summary, then drive the SHIPPED Songs-tab preview for that row and read the sandbox renderer's own label.
  // The two must name the same plan note count, the same resolved-sample count, the same DIR row count, the same tempo
  // and the same echo state, and the preview must render audio. A preview that fell back to the Player names itself in
  // its label and therefore FAILS here instead of passing as merely "audible".
  [[nodiscard]] std::vector<std::string> snesPreviewParityForCheck(const std::vector<std::string>& fixtures);
  // RENDER THE BUILT NATIVE S-DSP ENGINE'S PCM for the gate (docs/189 P3c-3). This is the same engine object the
  // live callback will read, built at load through the one hub dispatch; the check proves the route on the real
  // document and that the output stays inside full scale (the headroom/saturation stage).
  QString renderSdspPcmForCheck();
  // THE PLAN-EQUIVALENCE AUDIT'S READBACK (docs/189 P3c-8): on the native anchor, the target-neutral plan must carry
  // exactly what the Player's own sequence plays; a converted/bridged or engine-rendered session is refused by name.
  QString psxPlanEquivalenceReportForCheck();
  // WHY THE NATIVE S-DSP ENGINE PATH IS INACTIVE for this session, or "<none>" (docs/189 P4): the named refusal the
  // surfaces/probe report instead of a silent zero-note engine session.
  QString sdspEngineRefusalForCheck() const;
  // THE SESSION HUB CARRIER'S REPORT (docs/189 item A): "hub: projected N track(s), M note(s) from 'id'" for every
  // open route (the projection is refreshed by `refreshFromModel`), or the named refusal. "<none>" before any song.
  QString sessionHubReportForCheck() const;
  // THE PLANNER'S FIDELITY LEDGER for the session hub carrier against the SELECTED output driver (docs/156 increment 6,
  // docs/189 item C's named-loss requirement): one entry per effect family/field the source uses, each marked
  // native/translated/baked/approximated/dropped with a reason, plus the `auditFidelityLedger` result. This is the first
  // live consumer of `hub::planHubScore`: the ledger is reported, not yet consumed by a writer.
  QString sessionHubPlannerReportForCheck() const;
  // THE DOCS/159 SEAM END TO END, on the open document (docs/158 D158-4): project -> hub edit through the hub/editor
  // primitives -> SAME-DRIVER effect bake back into the native document. Reports the unedited (must be a no-op) and the
  // edited bake (must change native events), so the hub-edit pipeline is proven in the shipping binary before the UI
  // tabs are wired to it.
  QString sessionHubEffectBakeReportForCheck();
  // DRIVE THE SHIPPED DELETE HANDLER on an effect tab an open source-byte song uses, and report whether the deletion
  // removed the tab AND whether the hub carrier re-projected afterwards (docs/158 D158-4: the edit is a hub edit, the
  // native commands follow). "<none>" when the document has no mappable in-use tab.
  QString hubEffectDeleteReportForCheck();
  // THE HUB-FIRST EDITED EXPORT, END TO END (docs/158 D158-4, docs/189 item C): export the open source-byte document
  // through its own writer, RE-OPEN the exported file, and prove the round trip (volume commands/notes preserved);
  // then perform the shipped hub-first Volume-tab delete and export AGAIN, proving the exported file no longer carries
  // the deleted commands while the notes are untouched. Returns a one-line report with the counts and pass flags.
  QString editedExportRoundTripReportForCheck();
  // THE HUB -> AKAO-PSX PROJECTION on the open session (docs/189 item D): realize the session's hub carrier into an AKAO
  // sequence, project it BACK into the hub and report whether every note survives. The realization is not wired into
  // playback or a writer yet; this check proves the artifact on a real document and names what it does not carry.
  QString sessionHubRealizeReportForCheck();
  // WHICH MODEL IS SOUNDING after a project load: the native document, or (when the stored HUB0 diverges) its realization.
  [[nodiscard]] QString hubPlaybackReportForCheck() const { return hubPlaybackReport_; }
  // DRIVE THE HUB-FIRST PLAYBACK DECISION on the open document: make the hub diverge from the document, save a project,
  // load it, and report whether the PS1 Player was handed the realized HUB0. A check seam, not a UI action.
  QString hubAuthorityPlaybackReportForCheck();
  // PROVE SPC0 SURVIVES SAVE/LOAD AND DRIVES THE ENGINE (docs/189 E): save this S-DSP session, load the project back, and
  // report whether the recovered snapshot material built the engine and whether the (divergent) hub planned it.
  QString projectSnapshotPlaybackReportForCheck();
  // PROVE THE HUB-FIRST EDITED EXPORT (docs/189 C/D): diverge the hub (one note transposed), then export through the
  // ff7 host route and report whether the writer was handed the HUB'S REALIZATION rather than the document.
  QString hubRealizationExportReportForCheck();
  // PHASE C READINESS (docs/189 189.10.1): on an SD2 session, prove the profile-aware table API the SD2 encoder will
  // reuse (probe + locateFf5Tables/readFf5InstrumentTables with AkaoV3Profile::Sd2) works on a REAL fixture.
  QString sd2ProfileReadinessReportForCheck();
  // THE PHASE C WRITER PROOF (docs/189 189.10.1): edit an SD2 note, export through the SD2 driver (which must fall
  // back to the new re-encoder), decode the written file with the SD2 profile and report its note count/key change.
  QString sd2EditedExportReportForCheck();
  // THE SUZUKI RE-ENCODER PROOF (docs/189 189.10.3): edit a note, export through the sd3/smrpg driver (which falls
  // back to the new re-encoder), reopen the written file and report its note count / key. The verbatim path is
  // exercised separately by the unedited exports in the writer tests.
  QString suzukiEditedExportReportForCheck();
  // THE LUFIA WRITER PROOF (docs/189 189.10.2): edit a note, export through the lufia1/lufia2 driver (the real writer
  // that replaces the old pending stub), reopen the file and report its note count / key.
  QString lufiaEditedExportReportForCheck();
  // P5 PROOF (docs/189 P5): what the selected NES-declaring target is DECLARED to run, what is actually running, whether
  // the 2A03 renderer built, and its build summary/refusal - the one report the gate asserts against.
  QString nesApuEngineReportForCheck();
  // The IT/tracker target's own engine: declared vs running, built/active, the plan source and the named limits. Gate-
  // asserted on a real `.it` module; the SAME session-profile answer the Playback funnel reads (docs/189 P5).
  QString softwareMixerEngineReportForCheck();
  // The N64 target's own engine: declared vs running, built/active, the plan source, native material count and the AL aux
  // bus facts. Gate-asserted on a real N64 fixture; the SAME session-profile answer the Playback funnel reads (189.18).
  QString n64EngineReportForCheck();
  // THE SOUND-EFFECTS TAB'S ROW COUNT (2026-11-28): the enumeration is dispatched by the set's ABI, so a Conker
  // session must show the game's own 1,762-record list. A number rather than a claim, for the gate.
  [[nodiscard]] int n64SfxRowCountForCheck() const noexcept;
  // THE FILTER AUTOMATION AND THE GAME'S AUX BUS, derived once and used by BOTH the session load and the
  // song-list preview (2026-11-28): the preview must audition the same effects the session plays.
  [[nodiscard]] std::vector<akseq::play::N64RendererConfig::FilterMove> conkerFilterMovesFor(
      const akseq::codec::akao::Sequence& sequence) const;
  [[nodiscard]] std::vector<akseq::play::N64RendererConfig::PriorityMove> conkerPriorityMovesFor(
      const std::shared_ptr<const akseq::codec::n64::ConkerFxUsage>& fx) const;
  [[nodiscard]] int effectiveN64Voices() const;
  [[nodiscard]] std::shared_ptr<const akseq::codec::n64::ConkerFxParameters> conkerAuxBusParameters();
  // The PS2 SPU2 target's own engine: declared vs running, built/active, plan source, bank material and the measured
  // SPU2 reverb preset. Gate-asserted on a real FFX fixture (docs/189 P5, docs/122).
  QString spu2EngineReportForCheck();
  // The S-DSP material join for a check: bank rows that name their DIR slot and resolve through the snapshot directory
  // (Lufia bank rows must; a missing join means the native engine picks the wrong sample and says so here).
  QString sdspMaterialReportForCheck();
  // The stop-to-rewind latency through the SHIPPED path: play, render a block, stop, then render until the engine's tail
  // window closes. Reports the measured milliseconds and whether they are inside the 1.2 s window's bound (docs/189 P3c-3).
  QString sdspStopLatencyReportForCheck();
  // The same measurable bound for PAUSE through the shipped render path: rendered milliseconds until the pause
  // tail closes. The user's "a bit of a delay when a user clicks pause" was a 1.2 s tail; this must stay short.
  QString sdspPauseLatencyReportForCheck();
  // Compare the native S-DSP engine's tick->frame timeline against the PREVIEW engine's (the Player) on this session: a
  // tempo-law divergence between the hub plan and the Player shows up here as frame drift (user report 2026-11-15).
  QString sdspTimingReportForCheck();
  // THE LUFIA INPUT ADAPTER (docs/189 189.10.2): report the session hub projection (or the named refusal) for a real
  // Lufia (Neverland SPC700) document.
  QString lufiaHubProjectionReportForCheck();
  // HUB-FIRST EFFECT ADD ON AN AKAO-MODEL DOCUMENT (docs/189 C/D): the hub gains a lane point and the new AKAO-model bake
  // writes the command into the document - the ADD gesture's hub-first half, gate-verified before the UI handler uses it.
  QString akaoEffectAddThroughHubReportForCheck();
  // THE SHIPPED ADD HANDLER'S HUB-FIRST PATH (docs/189 C/D): add a level point through the hub and bake it into an
  // AKAO-model document. Returns false when the hub cannot carry the edit (the caller then uses the native path).
  bool addEffectThroughHub(int track, akseq::hub::HubLevelParam param);
  // THE HUB-FIRST IN-LANE VALUE EDIT (docs/188 D158-4 / docs/189 item B): the rack node's operand change becomes a hub
  // control-point value and the same AKAO-model bake writes the command back. Returns false for opcodes/families the hub
  // does not carry (the caller then uses the native path).
  bool setAkaoLevelThroughHub(int track, std::uint32_t eventOffset, std::uint8_t opcode, int operandValue);
  // Gate check: drive the SHIPPED rack handler's SetOperand action on a real AKAO document and prove the value came from
  // the hub (native operand updated, hub point updated) and that it reverts; `hub-first` is 1 only when that path ran.
  QString akaoLevelValueThroughHubReportForCheck();
  // The undo half of the same contract (docs/158 D158-4): a hub-first value edit, then the SHIPPED undo action, must
  // restore BOTH the native operand and the hub carrier (a stale carrier after undo is the failure this pins).
  QString akaoLevelValueUndoThroughHubReportForCheck();
  // DRIVE THE ENGINE'S LOOP BRACKETS for a check (docs/189 P4): render through the live callback's own block function
  // until the playhead passes the marked loop end, and report whether it wrapped to the loop start.
  QString sdspLoopReportForCheck();
  // DRIVE THE LIVE CALLBACK'S ENGINE PATH (docs/189 P3c-3 part 2b): play, render one device period through
  // `Playback::renderForDevice`, report peak/tick, then pause/stop and report the landing tick. The `AKSEQ_SDSP_RENDER`
  // experiment flag is set by the check BEFORE it loads the fixture.
  QString sdspCallbackReportForCheck();
  // Where the instrument manifest belongs: `instruments.json` beside the song, or empty when the song has
  // no path yet — matching where the Win32 shell put it (app/main.cpp:1294).
  [[nodiscard]] QString instrumentManifestPath() const;
  // THE MANIFEST OF THE SET THE SEQUENCE IS BEING CONVERTED INTO - selected by the running driver, not
  // by the song's folder, so a ROM import gets the FF7 catalogue rather than the FF4 list that sits in
  // an FF4SNES song folder. Answers the project's own FF7 catalogue when the running driver has none of its
  // own, because a source game's sample list is not a target set (see the definition's measurement).
  [[nodiscard]] QString targetInstrumentManifestPath() const;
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
  // THE REVERB PRESET, from the Songs tab's Reverb row. Song-wide, because `Sequence::reverbType` is one
  // halfword in the sequence header — the change is applied through the same model-change path tempo and metre
  // use, so it is undoable and reaches both the Player and the export.
  void onReverbPresetChange();
  // THE DIALOG'S ANSWER APPLIED. Split out of `onReverbPresetChange` so the headless check exercises the
  // same three steps the user's click does - write the header field, commit through `applyModelChange`,
  // report - rather than a second copy of them that could drift from the dialog path.
  void applyReverbPreset(int chosen);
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
  // What the reverb dialog said it would set, for `--report` and the headless check — the dialog's own summary,
  // so a check reads the value the user would have confirmed rather than a re-derivation.
  QString lastReverbSummary_;
  // Whether the click-to-seek probes passed, folded into the transport self-test's verdict.
  bool seekSelfTestOk_ = true;
  // Meter and tempo are editable because both are a length-preserving two-operand change inside an
  // event (docs/09 §9.9) — the same verified export path a note edit takes.
  void cycleMeter();
  void commitTempo(const QString& text);
  void checkSlurTrimmed(int track, std::size_t eventIndex, int newDuration,
                        std::vector<akseq::edit::Shift>* shifts = nullptr);
  // Re-read the metre from the model into the field, so a newly opened song cannot leave the field showing a
  // signature the sequence does not have. The field is read-only now, so this is the ONLY thing that writes it.
  void refreshMeterField();
  // The audio RAM budget, from the sequence's own size and the parsed bank.
  void refreshAramPane();
  // PUSH THE SESSION'S OUTPUT TARGET INTO THE DISPLAYS THAT READ ITS HARDWARE BUDGET (docs/87 §3): the VU
  // strip's channel budget and the ARAM pane's limit/colours. Called from `applyOutputTarget` — the one
  // write that puts a target in force — and from the two other places that change the driver in force
  // (`onDriverChange`, and `setOutputDriverForCheck`'s plugin branch), so the surfaces cannot be left
  // describing the previous target after a change. Deliberately the ONLY feeder: a second source of truth
  // here is how the strip and the ARAM budget come to disagree about which machine is selected.
  void pushOutputTargetToDisplays();
  void resetReverbPlaybackState();
  // THE LIMIT IS THE CURRENT OUTPUT DRIVER'S MAXIMUM, AND THE USED FIGURE IS THE LOADED SONG'S OWN COST.
  //
  // The user's rule, 2026-10-13: *"the total RAM should be what the current driver's hardware supports, which
  // is FF7, which is PSX, which is 512K"*, and *"The song's sequence data, and the amount of RAM used for the
  // samples used in that song only. That being said samples may swap in and out at any time based on what the
  // musician uses from the master sound library, the usage should be re-evaluated if that's the case"*.
  //
  // So: `limit` is `runningDriver().budget.aramBytes` and nothing else — the day a Super Famicom driver is
  // `Current`, this reads 64 KiB because that function says so. `samples` is the LOADED SONG's sample bytes,
  // resolved live through `AkaoBank::articulationForProgram` — the same table the player sounds notes with —
  // so re-mapping a slot in the import modal moves this number. `libraryBytes` is the whole bank's section
  // bytes, kept BESIDE it rather than instead of it, and the two are labelled apart on screen.
  //
  // FF7 IS THE CASE THAT SHOWS WHY "SONG" AND "BANK" USUALLY COINCIDE: the user's words are that "FF7 loads all
  // of its sound bank for every song except for One Winged Angel where it overwrites some of its library for
  // the choirs", so for a PSF song the samples-used figure IS the bank's total.
  struct AramFigures {
    long long used = 0;
    long long limit = 0;
    // THE LOADED SONG'S OWN SAMPLES — the row the pane and the card print.
    long long samples = 0;
    // THE WHOLE LOADED BANK'S SAMPLE BYTES, for the labelled second figure: for an FF5/FF6 import this is the
    // game's imported library, and for a PSF song it equals `samples`.
    long long libraryBytes = 0;
    long long opcodes = 0;
    long long echo = 0;
    // An ESTIMATE of the driver's own resident footprint, zero when nothing measured it — never a number
    // invented to make a breakdown look complete. It is a member of the sum, so the pane's parts add up.
    long long driverRuntime = 0;
    // The OUTPUT driver whose maximum `limit` is, and whose chip the pane's label names. Carried so the label
    // cannot be taken from a second, differently-resolved driver and describe a different machine from the
    // number beside it.
    std::string outputDriverId;
    // THE PLAYBACK UNIT THESE FIGURES BELONG TO (docs/189 D189-5/D189-6, 2026-11-13): the engine ACTUALLY
    // sounding the session in this build, the engine the selected output driver declares, and whether the
    // running one is the PS1 SPU fallback. `limit` is the RUNNING engine's sample memory (0 = no fixed
    // ceiling), so no surface can show one machine's ceiling as another's — the N64 pane printing the PS1's
    // 512 KiB (docs/188 M4) is the defect this field exists to make impossible. Untranslated engine names.
    std::string playbackEngine;
    std::string playbackDeclaredEngine;
    bool playbackFallback = false;
    // WHAT THE SAMPLE FIGURE IS MADE OF, so the report can show which quantity it is rather than a bare number:
    // the distinct articulations the song's programs select, the bank's own articulation count, how many
    // distinct programs the sequence changes to, and how many of those select nothing (percussion and noise
    // voices legitimately select no sample, and they contribute zero rather than an invented byte count).
    int songArticulations = 0;
    int bankArticulations = 0;
    int programs = 0;
    int unmappedPrograms = 0;
  };
  [[nodiscard]] AramFigures aramFigures() const;
  // THE RUNNING PLAYBACK UNIT FOR *THIS SESSION* (docs/189 P3c-3 part 3). `runningPlaybackFor` is a PROFILE answer:
  // it cannot see that this session's native S-DSP engine actually built and is rendering. This is the ONE place
  // the session's real engine is folded into the declared-vs-running answer, so the ARAM pane, the Songs card and
  // the SongFacts readback cannot disagree about which machine is sounding the song.
  [[nodiscard]] akseq::config::RunningPlayback runningPlaybackForSession(
      const akseq::config::PlaybackProfile& declared) const;
  // THE SAMPLE HALF OF THE FIGURES, filled from the bank and the sequence as they are RIGHT NOW. Separate
  // because it is the half with the rule in it (see `AramFigures`), and because `aramFigures()` must stay a
  // small, obvious function: this is called on every refresh, so a re-map in the import modal is reflected
  // without anything being remembered between frames.
  void aramFillSamples(AramFigures& out) const;
  // THE DRIVER THAT IS RUNNING, as opposed to the one the song is labelled with. Only a `DriverStatus::Current`
  // driver is implemented and playing (see `config/driver.h`); a `Future` row — a ROM import's "ff4", or an id
  // from an old settings file — describes hardware this build does not run, so every BUDGET the panes show
  // comes from here, including the ARAM maximum.
  // It exists as one function because reading the budgets off `driverId_` in one place and off the running
  // driver in another is exactly how an FF4 import came to show a SNES voice count beside a PlayStation ARAM
  // total.
  [[nodiscard]] const akseq::config::MusicSystemDriver& runningDriver() const;
  // THE EFFECT'S NAME FOLLOWS THE HARDWARE, NOT THE FORMAT. The editor's one `EffectKind::ReverbDepth` slot
  // covers two different hardware objects: the PlayStation SPU's REVERB and the S-DSP's ECHO. The user's rule
  // (2026-10-19): "When the sequencer is in PSX mode, the effect name is 'Reverb'. When the sequencer is in
  // SNES mode, the effect name is 'Echo'." The family is the RUNNING DRIVER's, so an FF7 song played through
  // an ff4 output target is in SNES mode and names an echo. `effectNameFamily()` is the core's enum;
  // `effectName()` is the localized word; `effectNameUpper()` is the same word for the uppercase column
  // captions (the instrument strip and destination table).
  [[nodiscard]] akseq::edit::EffectNameFamily effectNameFamily() const;
  [[nodiscard]] QString effectName() const;
  [[nodiscard]] QString effectNameUpper() const;
  // Push the current effect name into every widget that owns its own words (rack tabs/lanes, the Songs card,
  // the transport's hints, the instrument panel) and the View menu's item. Called whenever the output target
  // changes (`pushOutputTargetToDisplays`) and after a language change (`retranslateUi`), so the name cannot
  // be right in one language or one mode and stale in the other.
  void applyEffectNamesToUi();
  // THE SONG INFO PANE'S "Current Driver System" CHANGE BUTTON: build the modal, and if it is accepted put
  // the chosen driver in force. The pane asks and this writes, the same split every other pane action uses.
  void openDriverChangeDialog();
  // PUT A DRIVER IN FORCE WITHOUT THE MODAL, for a headless check. This is the same write the accepted dialog
  // performs (`onDriverChange`), not a second path: the check exists to measure what the SESSION does when the
  // output driver changes, and a stub that set the id alone would measure nothing. Returns the driver id that
  // ended up in force, or empty when the id is not a `Current` driver this build can run.
  [[nodiscard]] std::string setOutputDriverForCheck(const QString& driverId);
  // THE SAMPLE-TO-FM WORKBENCH FOR A SONG WHOSE OUTPUT TARGET IS MEGA DRIVE-FAMILY.
  // Called at the end of maybeOfferTargetLibraryMapping (driver change and visible loads) and
  // directly by load paths that ran before the window was shown (command-line loads): the
  // workbench is scheduled on the event loop, so a pre-show load opens it after `window.show()`.
  // It is a no-op when the target is not a Genesis-family driver, when the source already is one,
  // when the bank has no convertible sample rows, or during a check run that suppresses modals
  // (unless AKSEQ_SMP2FM_UI_ACCEPT names the headless accept pass).
  void maybeAutoOpenSampleToFmDialog();
  // THE CHANGE BUTTON'S PATH, WITH A SONG ALREADY OPEN - the order a user takes and the one
  // `setOutputDriverForCheck` cannot reach (it runs before the load, whose own `applyOutputTarget` then wins).
  // This calls `onDriverChange` and nothing else, so a check measures the real refresh: the session model
  // rebuild, the Player reload and every pane that follows them. Returns the driver id in force, or empty when
  // no song is loaded or the id is not a `Current` driver this build can run.
  [[nodiscard]] std::string changeDriverAfterLoadForCheck(const QString& driverId);
  // CHECK SEAM: the user's own driver-base document for a non-FF7 PSF export.
  void setOutputDriverBaseForCheck(const QString& path);
  // CHECK SEAM: the mapping modal's consolidation answer for a HEADLESS Convert Original (the modal reads
  // a checkbox; a script cannot). 0 means leave the track list alone. The same budget the accepted modal
  // would return is applied through `applyTrackConsolidation`, so a headless run measures the real path.
  void setSnesConsolidateForCheck(int budget);
  // The write itself, separated from the modal so the check and the click share one body: a check that set
  // `currentDriverId_` on its own could pass while the path a user takes did nothing.
  void onDriverChange(const QString& driverId);
  // ============================================================================
  // THE OUTPUT TARGET A LOADED SONG TARGETS (the user's rule, 2026-10-18; docs/86)
  // ============================================================================
  //
  // "Every game's driver set should target its corresponding output target if it exists. If FF8 is loaded,
  // FF8's output needs to be targeted. If FF7's song is input, it should be targeting the FF7 output.
  // Currently there's no FF1 to 6 output driver (requires more work) but it should use the lowest target by
  // default, so that would be FF7."
  //
  // `outputTargetForLoadedSong` is the rule; `applyOutputTarget` is the one write that puts a target in
  // force (session id, export default, the Player's allocation policy and FF9's reserved-voice cursor).
  // Every load path calls it before the Player is built, so playback, the VU meter and the export dialog
  // cannot disagree about which driver is the output.
  [[nodiscard]] std::string outputTargetForLoadedSong(const std::string& sourceDriverId) const;
  // Does the target's allocation policy need the dynamic (lowest-priority) player? FF8/FF9 yes, FF7 no.
  [[nodiscard]] bool outputTargetUsesDynamicAllocation(const std::string& driverId) const;
  // DOES A SNES IMPORT NEED THE INSTRUMENT-MAPPING MODAL? The user, 2026-10-18: "why is the map modal popping
  // up when an input and output driver match? it doesn't do that for FF7, it shouldn't do that for
  // FF4/5/6/8/9." The modal is the TRANSLATION CONTROLLER (docs/86 §3.0): it maps one music system's
  // instruments onto ANOTHER's, so a song already in its target's own system has nothing to translate. This
  // is the same `sourceMatchesTarget` predicate the FF8/FF9 path uses, exposed for the SNES modal. A forced
  // cross-system target (`--output-driver ff7`, or the Song List's target combo) still asks.
  [[nodiscard]] bool snesImportNeedsInstrumentMapping(std::string_view sourceDriverId) const;
  // WHAT THE LAST SNES IMPORT DECIDED, for `--report` and the check surfaces: either
  // "skipped: FF5 -> FF5 needs no translation (PASS)" or
  // "shown: cross-system translation to ff7 needs instrument mapping". Printed so a headless run can prove
  // the modal question was not asked (a suppressed modal produces no visible difference otherwise).
  [[nodiscard]] std::string snesMappingDecisionForCheck() const;
  void applyOutputTarget(const std::string& driverId);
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
  // THE WRITE-MODE MIXER COMMIT. With a track's W button on, a finished mixer drag lands here: the value
  // is inserted into the sequence as a real AKAO event (0xA3 Volume / 0xAA Pan, one operand) at the
  // playhead, through `applyModelChange` so the edit joins the undo stack like every other one. Without
  // W, a mixer drag never reaches this — the song's file is untouched.
  void writeMixerEvent(int track, std::uint8_t opcode, int value, const char* mnemonic,
                       const char* undoKey);
  // Pushes the stored mixer values to whatever Player currently exists. Called after every Player
  // rebuild, because an edit that rebuilds the Player would otherwise reset the whole mixer.
  void applyMixer();
  // WHAT THE SONG IS PLAYING, pushed into the arrangement's rows: the Player's live per-track volume and
  // pan, so a row's level bar and pan knob follow the sequence's own events as the playhead moves.
  void pushLiveMix();
  // THE HARDWARE CHANNEL METERS' ONE FEEDER, called by the play timer on every poll. The strip follows the
  // Player that is actually SOUNDING: the sandbox Player while a Song List preview plays, the main Player
  // otherwise (the user, 2026-11-03: "Is there a way to make the VU meters play when a song is previewing?").
  void updateChannelMeters();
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
  void closeEvent(QCloseEvent* event) override;

 private:
  void buildUi();
  void applyTheme();
  void refreshFromModel();
  // KEEP THE SESSION HUB CARRIER CURRENT (docs/189 item A): projected from the current document + its bank whenever the
  // model's shape or the source driver changed. One funnel, so open/edit/undo all update it without 15 call sites.
  void refreshSessionHubProjection();
  // CAPTURE THE NATIVE S-DSP ENGINE'S MATERIAL FROM SNAPSHOT BYTES (docs/189 E): the one place that derives the
  // ARAM/DIR/DSP-register material, used by the .spc open route AND by a project load that carries SPC0. Returns false
  // when the bytes are not a snapshot this build can read.
  bool captureSdspMaterialFromSnapshot(std::span<const std::uint8_t> bytes);
  // THE SESSION HUB SIGNATURE: model revision, undo/redo depths, song path and shape counts. Used by the refresh to
  // decide whether the carrier is current, and by the project loader to ADOPT a stored HUB0 without an immediate
  // re-projection overwriting it (docs/189 item E).
  [[nodiscard]] std::uint64_t sessionHubDocumentSignature() const;
  // REBUILD THE SESSION'S OWN INSTRUMENT MODEL AND THE OUTPUT CATALOGUE THE MAPPING MODAL'S SUGGESTIONS SCORE
  // AGAINST. The visible model comes from the loaded document (its imported model/bank, names and FM voices);
  // the target catalogue is kept beside it and only mapping uses it.
  //
  // `refreshFromModel` builds it from the PLAYER's bank, which for a source import is the SOURCE game's bank,
  // and then overlays the catalogue at `targetInstrumentManifestPath()`. Every load path needs that same
  // construction, and the one path that did not have it is the session's DRIVER CHANGE: `onDriverChange`
  // switched the driver and refreshed the panes, so the suggestions kept the model built under the previous
  // driver. This helper is the single place the construction lives, so a path that changes which catalogue is
  // the target cannot leave the model behind. Both the pane's copy and the shell's are rebuilt, because the
  // pane shows the model and the shell converts with it.
  void rebuildInstrumentModelFromTargetManifest();
  // The folder's .psf/.minipsf files, in the sorted order the modal lists them. One helper for both the
  // dialog and the check that photographs it, so the two cannot disagree about what a row is.
  [[nodiscard]] std::vector<std::filesystem::path> folderSongPaths() const;
  [[nodiscard]] bool isNesRomOpen() const {
    return !romBytes_.empty() && nesRomProbe_.game != akseq::codec::nes::NesGame::Unknown &&
           nesRomProbe_.songCount > 0;
  }
  void onRailChanged(int index);
  // NO SONG, NO TABS. Every tab describes a sequence, so with nothing loaded all five rail buttons hide
  // and the stack shows the empty-state page — the rail itself stays visible, which is the one piece of
  // this the shell's older rule kept and this rule keeps too.
  void updateLoadedState();
  void onTrackSelected(int track);
  void updateInstrumentReadout();
  [[nodiscard]] int selectedTrack() const;

  // The icon rail is built here so the icons can be regenerated when the theme changes.
  // (`buildSidebar` used to be declared here as well. It was never defined and never called: `buildUi` builds
  // the body and `buildRail` builds the rail, and a third name for the same construction is a name a later
  // reader would follow into nothing.)
  QWidget* buildRail();
  void applyRailIcons();

  // The --update-source value, kept so the Help menu's manual check uses the same feed as the launch check.
  std::string updateSourceOverride_;
  Theme theme_ = Theme::dark();
  akseq::codec::akao::Sequence seq_;
  // THE SESSION'S HUB CARRIER (docs/189 item A): every open route ends in `refreshFromModel`, which keeps this
  // projection of the CURRENT document beside the native model, so the shell always has the one central format for
  // the open song. Refreshed when the document signature changes (open, edit); the report names the projection or its
  // named refusal. The N64 route also fills `ImportedSong`'s own carrier through the contract helper.
  akseq::hub::HubScore sessionHubScore_;
  std::vector<std::string> sessionHubReport_;
  bool sessionHubAttempted_ = false;
  std::uint64_t sessionHubSignature_ = 0;
  // Every model mutation bumps this, so the session hub carrier re-projects after a VALUE edit (event counts do not
  // change then, and a counts-only signature would leave the carrier stale) and after undo/redo. New documents are
  // separated by the song path mixed into the signature.
  std::uint64_t modelRevision_ = 0;
  // HUB-FIRST PLAYBACK (docs/189 E+D): true when the project's stored HUB0 DISAGREES with the document's projection.
  // The PS1 Player is then handed the hub's own realization, and `hubPlaybackReport_` names which model is sounding.
  bool sessionHubDivergent_ = false;
  QString hubPlaybackReport_;
  // TRUE while the session hub came from a loaded project's HUB0 (docs/189 E): the signature is pinned AGAIN after the
  // load's undo/transport state settles, so the refresh at the end of the load cannot re-project over the stored hub.
  bool sessionHubAdoptedFromProject_ = false;
  // TRUE when the session hub carrier disagrees with the document's own projection (note-for-note, including pitch and
  // duration, so an edit that only moves a note is seen). Used by the hub-first EDITED EXPORT (docs/189 C/D).
  [[nodiscard]] bool sessionHubDisagreesWithDocument() const;
  // The flattened program image, kept because the Player needs the sequence overlay for its drum kits
  // (0xEC) and because an export has to preserve the bytes the model does not determine.
  std::vector<std::uint8_t> flattened_;
  // THE IMPULSE TRACKER PER-NOTE VELOCITY TABLE (docs/138 §4.6), and the import's own instrument list.
  // Both are null for every document that is not an IT import: per-note velocity is an EDITOR EXTENSION the
  // model deliberately does not carry (AKAO has no velocity byte), and the instrument list is the source's
  // own key-split map. The Velocity tab exists only while `velocities_` is non-null, which is the user's
  // "only use it for Impulse Tracker for now".
  std::shared_ptr<akseq::edit::NoteVelocities> velocities_;
  std::shared_ptr<const akseq::config::InstrumentModel> importedInstrumentModel_;
  // THE N64 DOCUMENT'S OWN INSTRUMENT LIST (user report 2026-11-12: "the instrument lists are not actually from
  // the N64 inputs, they're showing ff7 inputs"). The N64 input driver fills no `ImportedSong::instrumentModel`
  // and an N64 bank carries no articulation names, so without this the pane and the track rows fall back to the
  // FF7 catalogue. Built ONCE per N64 import from the bank the import just built
  // (`n64InstrumentModelFromBank`), and gated on `driverId_ == "n64"` everywhere it is read, so a later FF7
  // document cannot inherit it. Null for every non-N64 document and for a degraded set whose bank did not
  // build (the report names that state; a fabricated list would not).
  std::shared_ptr<const akseq::config::InstrumentModel> n64InstrumentModel_;
  // ONE SAMPLE CACHE PER OPEN N64 SOURCE (conker_cache.h): the 149 Conker songs share one B1 bank,
  // so a later song reuses the decoded/encoded rows instead of paying the 0.6-2.7 s transcode again.
  // Replaced when a different source is adopted; the key includes the sample bytes, so it cannot
  // serve one ROM's row for another ROM's sample.
  std::shared_ptr<akseq::codec::n64::ConkerSampleCache> n64ConkerCache_;
  // CONKER'S OWN EFFECT USAGE (2026-11-28): the per-track volume/pan/reverb-send/surround/filter state and the
  // game's own aux-bus parameters. The Song Info pane's N64 rows show them instead of the EAL preset text, so
  // the filter's cutoff and resonance are visible for a Conker song. Null for every other family.
  std::shared_ptr<const akseq::codec::n64::ConkerFxUsage> conkerFx_;
  std::optional<akseq::codec::n64::ConkerFxParameters> conkerFxParams_;
  // THE SOUND LIBRARY the MIDI import patch-matches against, when one was imported (docs/153 §153.7). It
  // holds the parsed file (PCM kept) plus the editable catalog; empty until `Import SoundFont` succeeds.
  std::shared_ptr<const akseq::sf2::Sf2ImportResult> sf2Library_;
  std::vector<std::string> lastSf2ImportReport_;
  Playback playback_;
  // The FF7 PC port's articulation names, read from names.json beside the bank. Empty until the user
  // supplies them, in which case every label falls back to the number — which is an honest fallback,
  // not a failure.
  akseq::config::InstrumentNames instrumentNames_;

  TransportBar* transport_ = nullptr;
  QWidget* rail_ = nullptr;
  // The song list was a member here once, then a pane of the Songs tab; it is the SongListDialog modal
  // now (see `showSongListDialog`).
  QSplitter* bodySplit_ = nullptr;
  QSplitter* verticalSplit_ = nullptr;
  // The main body: page 0 the editor, then one page per tab that needs width. A tab swaps the body
  // rather than shrinking its pane into the navigation column.
  QStackedWidget* mainStack_ = nullptr;
  ArrangementView* arrangement_ = nullptr;
  PianoRollView* roll_ = nullptr;
  EffectLanesView* lanes_ = nullptr;
  // The effect rack: the lanes with a tab strip along the bottom, one tab per effect the selected track
  // has inserted. The user's item 7.
  EffectRackView* rack_ = nullptr;
  // THE ONE POSITION INDICATOR, drawn over every pane at once. See the header: three panes each drawing
  // their own bar cannot become one bar by agreeing about zoom, and two of the three were wrong anyway.
  PlayheadOverlay* playhead_ = nullptr;
  // The overlay's host: a plain container holding the splitter and the overlay, so the overlay can span
  // every pane at once. A splitter child clips to its own rectangle and could never draw a bar across the
  // seams between panes.
  QWidget* timelineHost_ = nullptr;
  // Detached Piano Roll + Effect Rack window and its synchronized second playhead overlay.
  bool editorDetached_ = false;
  QWidget* detachedEditorWindow_ = nullptr;
  QWidget* detachedHost_ = nullptr;
  QSplitter* detachedSplit_ = nullptr;
  PlayheadOverlay* detachedPlayhead_ = nullptr;
  QAction* popOutEditorAction_ = nullptr;
  QAction* noteVolumeGradientAction_ = nullptr;
  QAction* notePitchBendAction_ = nullptr;
  QRect detachedGeometry_;
  int detachedRackPercent_ = 28;
  // The envelope pane emits on every field change; the bank write it asks for costs a Player rebuild, so it
  // is COALESCED behind this timer. One write when the user stops turning, not one per pixel.
  class QTimer* envelopeWriteTimer_ = nullptr;
  std::array<std::uint8_t, 8> pendingEnvelopeFields_{};
  bool hasPendingEnvelope_ = false;
  // The last rectangle `layoutPlayheadOverlay` asked for, reported so a geometry that never reaches the
  // overlay can be told from one that reaches it and is then ignored.
  QRect overlayGeomCalls_;
  int followScrolls_ = 0;
  int followHolds_ = 0;
  MmlView* mml_ = nullptr;
  QWidget* mmlPage_ = nullptr;
  // The MML pane's Edit/Apply/Cancel, which the Win32 pane had and the port dropped. The shell owns the
  // actions and the sequence write; the view owns the text.
  QPushButton* mmlEditButton_ = nullptr;
  QPushButton* mmlApplyButton_ = nullptr;
  QPushButton* mmlCancelButton_ = nullptr;
  void setMmlRim(const QColor& colour, int widthPx);
  void enterMmlEditMode();
  void leaveMmlEditMode();
  void applyMmlEdit();

  // ---- THE HEX VIEWER (docs/89) -----------------------------------------------------------------
  //
  // THE SHELL OWNS THE SOURCES, THE PANE OWNS THE PIXELS. The pane cannot know which documents the session
  // has (it has no sequence, no loaded file and no ROM); the shell owns all three, so it builds the
  // `HexDocument` list from its own state and hands it over. The documents are kept HERE too, because the
  // live playhead spans and the checks must read the SAME document the grid is showing rather than a second
  // rebuild that could disagree with it.
  //
  // REBUILT, NOT MUTATED. `refreshHexView` runs from `refreshFromModel` (every load and every edit) and
  // rebuilds the document from the current model, which is what makes the grid show the EDITED bytes — the
  // user's "show real time changes". The loaded container's own bytes do not change while editing, so they
  // are kept in `documentBytes_` and only re-described when the load changes them.
  HexPane* hex_ = nullptr;
  class TrackerView* trackerView_ = nullptr;
  // THE SCORE (SHEET MUSIC) TAB (docs/149). Inserted ABOVE the Sequencer tab at the user's instruction
  // (2026-10-26), so the rail order is SongList, Info | Instruments, Samples | Score, Sequencer, Tracker, MML.
  // The view owns pixels; the model, the engraving and every effect annotation are core's.
  ScoreView* score_ = nullptr;
  // The documents currently offered, in selector order, and the same documents' stable ids (the pane's rows
  // carry their labels; the check needs to know which row is which kind).
  std::vector<HexPane::Source> hexSources_;
  // THE LOADED DOCUMENT'S OWN BYTES, for the container source: the PSF file, the `.spc`, a ROM. Empty for a
  // new song and for an imported model that has no document of its own (an honest empty list rather than a
  // previous song's file).
  std::vector<std::uint8_t> documentBytes_;
  QString documentLabel_;
  // "psf", "spc", "nes-rom", "snes-rom". Says how `documentBytes_` is described; empty means none.
  std::string documentKind_;
  // TRUE ONLY WHILE `seq_` IS THE SEQUENCE DECODED FROM `flattened_` ITSELF. For a native FF7 PSF the two are
  // one object; a converted import (FF8/FF9/SNES/NES/MIDI) replaces the model while `flattened_` stays the FF7
  // host image, and annotating those bytes as this song's notes would explain the WRONG bytes confidently.
  // The flag is the one fact the hex pane's sequence source is gated on.
  bool hexSequenceMatchesImage_ = false;
  // Set by `refreshFromModel`, consumed when the MML tab is actually shown: a hidden pane does not need a
  // 64 KiB SPC decoded on every keystroke, and building it lazily is what keeps editing responsive.
  bool hexNeedsRefresh_ = false;
  // Build the selector's rows from the shell's state: the sequence program image (when the loaded model IS
  // that image's own FF7 sequence), the loaded container, the supplied `.spc` snapshot and the open ROM.
  [[nodiscard]] std::vector<HexPane::Source> buildHexSources();
  // Rebuild the pane's rows from the model, preserving the selected row and byte where they still exist.
  void refreshHexView();
  // The transport poll's per-tick half: the byte ranges of the events the CURRENT document says are sounding.
  void refreshHexLiveSpans(std::int32_t tick);
  // Remember the loaded document (or clear it) so the container source describes THIS song's file.
  void setLoadedDocument(std::vector<std::uint8_t> bytes, QString label, const char* kind);
  void clearLoadedDocument();
  // A click on a hex byte: when the byte belongs to a decoded event, seek there and say so. Same gesture
  // family as the MML pane's click-to-seek, so a user who learned one pane can use the other.
  void onHexByteSelected(std::int64_t offset);
  // THE TWO PANES WHOSE ENTIRE CONTENT IS A RENDERING OF `seq_` — the MML text and the hex document — are
  // refreshed after an edit WITHOUT running `refreshFromModel`. That function is for a LOAD: it resets the
  // playhead and rebuilds the session-level readouts, which `applyModelChange`, undo and redo deliberately
  // preserve (they restore the transport position instead). Calling it from an edit would jump the playhead to
  // zero on every keystroke; calling this instead is what makes an edit visible in the text and the hex view.
  void refreshModelViewsForEdit();
  // THE INSTRUMENT PANEL'S BANK POINTER RESTS ON THE PLAYER'S. The pane holds a raw `const AkaoBank*` (one
  // owner — the Player — is the right rule for a bank that is a sample set, not a shared document), and
  // `Playback::load` frees the previous Player's bank when the image is its source. So EVERY path that
  // rebuilds the Player must re-point the pane immediately: the load paths do, `onDriverChange` does (docs/88
  // records that first ASan finding), and the edit paths — `applyModelChange`, undo, redo — now do too. The
  // 2026-10-19 ASan run found the edit-path omission as a heap-use-after-free that only crashed on the NEXT
  // song load, which is why it read as "the hex viewer crashed the SPC fixture" during this round.
  void syncInstrumentPanelBank();
  InstrumentPanel* instruments_ = nullptr;
  // The Songs tab's own body — inventory §1.12.4, the 27-element detail panel. It is a page of its own
  // because the tab named Songs was showing the EDITOR, which is the Sequencer's pane: the report was
  // "the songs pane is a literal copy of the sequencer pane. None of the title/driver/etc stuff are
  // there", and both halves of that were true.
  SongPanel* songPanel_ = nullptr;
  // Fills `songPanel_` from the current song, bank and layout. Called wherever the model changes.
  void refreshSongPanel();
  SongListPane* songListPane_ = nullptr;
  SongListDialog* activeSongListDialog_ = nullptr;
  void refreshSongListPane();
  // The wrapper applies the sound-effect policy AFTER the branch started its own player/engine: every
  // preview branch returns straight out of the dispatch, so the no-loop rule belongs here rather than in
  // each of them (docs/212 - the user: "make sound effects not loop ... best if they don't loop in any
  // drivers").
  void previewPlaySong(int row);
  void previewPlaySongImpl(int row);
  void stopSongListPreview();
  // A SNES `.spc` row's preview, through the same decoder and bank the OPEN path uses (a list preview that
  // played something else would violate the one rule previewPlaySong's FF8/FF9 branch records). Returns
  // false when the snapshot is a family this build cannot play from a bare file (FF4's V1); the caller shows
  // the usual preview error then.
  [[nodiscard]] bool previewSpcRow(const std::filesystem::path& path, unsigned sampleRate,
                                   const akseq::config::MusicSystemDriver* targetDriver);
  // The bytes-level core of previewSpcRow (a synthesised cartridge image previews through it).
  // `standaloneSfx` tells the N-SPC branch the image is a SOUND EFFECT, whose driver ignores the
  // stream's `$E7` tempo and advances on its own SFX tick: without it every effect row auditioned
  // ~16% slow (the user's "sound effects playing at the wrong speed" in the Song List).
  [[nodiscard]] bool previewSpcBytesCore(std::vector<std::uint8_t> bytes, unsigned sampleRate,
                                         const akseq::config::MusicSystemDriver* targetDriver,
                                         bool standaloneSfx = false);
  // THE PREVIEW'S OWN ENGINE (docs/189 P5; user, 2026-11-16: "the preview and sequencer music should be the same, we
  // shouldn't be using the old engine"). Builds the SAME hub plan and the SAME play::SdspRenderer the sequencer builds for
  // this document + snapshot, and starts it as the sandbox renderer. The caller passes the model the sequencer's own open
  // path would install (the family's unbridged canonical sequence, with its header facts already set). Returns false when
  // this family/snapshot cannot build the native engine; the caller then keeps the documented Player fallback.
  [[nodiscard]] bool startSdspPreviewEngine(const akseq::codec::akao::Sequence& sequence,
                                             const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                             const std::string& sourceDriverId,
                                             const std::vector<std::uint8_t>& spcSnapshotBytes,
                                             unsigned sampleRate,
                                             const akseq::edit::NoteVelocities* velocities = nullptr);
  // THE GENERIC PREVIEW ENGINE PLUMBING for the other native targets (docs/189 P5): the SAME plan the sequencer builds
  // for this document, then the caller's renderer factory. `makeRenderer` receives an error buffer and may refuse by name.
  [[nodiscard]] bool startPreviewPlanRenderer(
      const akseq::codec::akao::Sequence& sequence,
      const std::shared_ptr<const akseq::play::AkaoBank>& bank, const std::string& sourceDriverId,
      const std::string& label,
      const std::function<std::unique_ptr<akseq::play::Renderer>(std::string*)>& makeRenderer,
      unsigned sampleRate, const akseq::hub::HubScore* hubCarrier = nullptr,
      const akseq::edit::NoteVelocities* velocities = nullptr);
  [[nodiscard]] bool startN64PreviewEngine(const akseq::driver::ImportedSong& imported, unsigned sampleRate,
                                           const std::string& abiName = {});
  // Push the loaded import's own instrument/sample model into the pane when it has one (GC/Wii, N64, IT);
  // otherwise build the bank-derived model. Centralised so a later refresh cannot put the FF7 catalogue back.
  void applyInstrumentPaneModel();
  // Decoded source PCM for the GC/Wii Samples tab and its audition; empty for every other family.
  std::vector<SampleViewPane::NativeSample> nativeSamples_;
  void auditionNativeSample(int sampleId, int key, int velocity);
  // THE SAMPLES TAB'S IMPORT (2026-11-21): pick a WAV, decode it to PCM, add it to the session's sample list
  // and audition it. The decode is canonical RIFF/WAVE PCM (8- or 16-bit, mono or stereo); compression and
  // float formats are refused by name rather than guessed at.
  void importSampleFromWav();
  [[nodiscard]] bool startGcPreviewEngine(const akseq::play::HubSchedule& plan,
                                          std::shared_ptr<const akseq::play::GcNativeMaterial> material,
                                          const std::string& label, unsigned sampleRate,
                                          bool auxReverb = true);
  [[nodiscard]] bool startNesPreviewEngine(const akseq::codec::akao::Sequence& sequence,
                                           const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                           unsigned sampleRate);
  [[nodiscard]] bool startSoftwareMixerPreviewEngine(const akseq::codec::akao::Sequence& sequence,
                                                     const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                                     unsigned sampleRate);
  [[nodiscard]] bool startGenesisPreviewEngine(const akseq::codec::akao::Sequence& sequence,
                                               const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                               const std::string& sourceDriverId, unsigned sampleRate);
  [[nodiscard]] bool startSpu2PreviewEngine(const akseq::codec::akao::Sequence& sequence,
                                            const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                            int reverbType, unsigned sampleRate);
  // APPLY A SYSTEM-MODE BUTTON PRESS (0=SFC, 1=PSX, 2=PS2): updates the session profile, the strip's
  // cell count, the ARAM limit/label and the Player's hardware voice ceiling.
  void applySessionSystemMode(int mode);
  void addEffectToTrack(int track, akseq::edit::EffectKind kind);
  void deleteEffectFromTrack(int track, akseq::edit::EffectKind kind);
  // THE HUB-FIRST DELETE for the families the hub projects and the differential bake can write back (docs/158
  // D158-4, docs/159 increment 3). Returns true when it applied the deletion; false means the caller should use the
  // dialect-vocabulary path (the family is not projected, or the hub lane was absent).
  bool deleteEffectThroughHub(int track, akseq::edit::EffectKind kind);
  // IS THIS FOLDER-SHEET ROW THE LOADED SONG? A `.spc` row compares the file it came from, everything else
  // compares the display path, which for a PSF IS the file.
  [[nodiscard]] bool isFolderRowCurrent(const std::filesystem::path& path) const;
  // WHICH OUTPUT DRIVER THE PREVIEW IS A PREVIEW OF (docs/83 §3, docs/86).
  //
  // THE USER: "When previewing a song and I change the output driver, it doesn't actually sound like the
  // other output drivers are changing." The preview Player is built by `previewPlaySong`, so the selected
  // target has to reach THREE properties of that Player: the S-DSP echo in place of the PS1 reverb for an
  // FF4/FF5/FF6 target, `LowestPriority` channel allocation for an FF8/FF9 target (and FF9's reserved-voice
  // cursor), and the PS1 reverb for the PS1 targets. This resolves the target: the Song List dialog's LIVE
  // combo first (so moving the combo and pressing play needs no reopen), then the headless check's seam
  // value, then the session target. It never writes `pendingOutputDriverId_` - that member is the
  // instruction for the next LOAD and must not be consumed by a preview.
  [[nodiscard]] std::string previewOutputDriverFor(int row) const;
  // The two target-dependent writes. `applyPreviewOutputTarget` mirrors EXACTLY what `applyOutputTarget`
  // does for a loaded song (allocation + FF9 reserved cursor, and the S-DSP voice ceiling only when the
  // preview document is a native SNES song); `applyPreviewTargetEffects` swaps the effect vocabulary - the
  // SNES targets run the S-DSP echo, built by `reverbToEcho` for a model that has only a PS1 reverb preset,
  // while a model that already carries a snapshot's S-DSP state keeps it.
  void applyPreviewOutputTarget(akseq::play::PlayerOptions& options,
                                const akseq::config::MusicSystemDriver* targetDriver,
                                bool sourceIsSnesNative = false) const;
  void applyPreviewTargetEffects(akseq::codec::akao::Sequence& sequence, const std::string& targetId);
  void startModalSongPreview(const akseq::codec::akao::Sequence& previewSeq,
                             const std::shared_ptr<const akseq::play::AkaoBank>& previewBank,
                             const std::string& targetDriverId,
                             bool preservePosition = false);
  void stopModalSongPreview();
  // THE EMPTY-STATE PAGE. With no song loaded every tab hides, so the body would be a bare stack widget
  // otherwise; this page says what is missing and where the way in is. It is the stack's page 5.
  QWidget* emptyPage_ = nullptr;
  QLabel* emptyLabel_ = nullptr;
  QLabel* emptyHint_ = nullptr;
  // The New Song dialog, shared by the File menu and the Song panel's button so they cannot diverge.
  void openNewSongDialog();
  void openAdaptationDialog();
  void openFmToSampleDialog();
  bool runFmToSampleDialog();
  void wireFmToSampleDialogCallbacks(
      akseq::ui::FmToSampleDialog& dialog,
      const std::shared_ptr<const akseq::play::AkaoBank>& sourceBank,
      const std::string& targetDriverId);
  void openSampleToFmDialog();
  bool runSampleToFmDialog(bool fromDriverChange);
  [[nodiscard]] bool hasConvertedGenesisInstruments() const;
  bool warnIfUnconvertedGenesisTarget(bool allowReopenDialog);
  void openPreferencesDialog();
 public:
  // `--mcp-port N` PUSHES THE FLAG THROUGH THE SAME TWO MEMBERS THE PANE SETS, so there is one path to
  // the listener rather than a second startup route that could disagree with the settings file. Called
  // by `main` after the window exists; the constructor has already applied the stored switch.
  void startMcpFromCommandLine(int port);
 private:
  void openAboutDialog();
  void openHelpDialog();
  // THE FEEDBACK ROUTES (2026-12-01): one handler for both Help-menu entries. `templateName` is the
  // `.github/ISSUE_TEMPLATE/` file name, so the menu and the URL cannot disagree about which form opens.
  void openIssueForm(const QString& templateName);
  // THE SNAP GRID (the user, 2026-10-24): the level, the triplet/dotted modifiers, the typed quantity and the
  // on/off switch, in ONE value that the snap pane edits and the three panes snap with. `SnapGrid` lives in
  // `ui/snap_grid.h`, beside the arithmetic that turns it into ticks.
  akseq::ui::SnapGrid snapGrid_;
  // ---- THE METRONOME (the user, 2026-10-24) ----
  // The clock runs on the SAME 8 ms poll the playhead uses, so a click and the position the user sees come from one
  // reading of the audio cursor. `metronomeLastBeat_` is the beat the clock has already sounded, which is how a beat is
  // sounded once and not once per poll.
  bool metronomeOn_ = false;
  int metronomeLastBeat_ = -1;
  int metronomeTicksPerBeat_ = 48;
  int metronomeBeatsPerMeasure_ = 4;
  bool metronomeSoundsTried_ = false;
  // The lead-in: measures to count before a fresh start, and the count-in's own clock (a QTimer at the song's beat).
  int metronomeLeadInMeasures_ = 0;
  int countInBeatsLeft_ = 0;
  int countInBeatIndex_ = 0;
  class QTimer* countInTimer_ = nullptr;
  void startCountInThenPlay();
  void stopCountIn();
  void setMetronomeEnabled(bool on);
  void ensureMetronomeSounds();
  // The beat the clock must sound next, from the tick the playhead is at. Split out so the self-test can ask for the
  // mapping the transport would apply at a given beat.
  [[nodiscard]] static akseq::ui::MetronomeSound metronomeSoundAtBeat(int beatInMeasure, int beatsPerMeasure);
  [[nodiscard]] QString metronomeReportForCheck() const;
  // Distribute `snapGrid_` to every pane that snaps. One function, so the guide line, the edit and the pane's own
  // readout cannot be reading three different grids.
  void applySnapGrid();
  // (No `sidebarBody_`: the per-tab content column is gone along with the fixed left column. The rail
  // swaps tabs and the stack swaps panes, which is all the old column did.)
  int scoreTabIndex_ = 4;  // the rail's Score entry (inserted above Sequencer, 2026-10-26)
  int trackerTabIndex_ = 6;  // the rail's Tracker entry
  int mmlTabIndex_ = 7;      // the rail's MML entry. The order is the user's 2026-10-24 grouping, with the
                             // Score tab inserted above the Sequencer on 2026-10-26:
                             // SongList=0, Info=1 | Instruments=2, Samples=3 | Score=4, Sequencer=5,
                             // Tracker=6, MML=7 (the two bars are layout-only -- `kRailSeparatorAfter` -- and
                             // take no index)
  QString songPath_;
  // THE FOLDER ROW A `.spc` SONG WAS OPENED FROM. `songPath_` is a DISPLAY string for every SNES import
  // ("[source] title", the shape the FF4/FF5 routes write so the title bar and Song Info show a name), which
  // cannot be compared with a folder listing entry. The Song List's active-row marker and the Songs tab's
  // selection read this when it is set, so opening CTSNES/102 Chrono Trigger.spc from the folder list keeps
  // that row selected instead of silently dropping the marker.
  QString songFolderFilePath_;
  std::filesystem::path songFolder_;
  std::filesystem::path archiveSourcePath_;
  std::filesystem::path archiveStagingDir_;
  std::string archiveAlbumTitle_;
  [[nodiscard]] bool isInsideArchiveStaging(const std::filesystem::path& path) const;
  void clearArchiveSourceState();
  int railIndex_ = 5;  // Sequencer tab is default (SongList=0, Info=1 | Instruments=2, Samples=3 |
                       // Score=4, Sequencer=5, Tracker=6, MML=7)
  int snapMode_ = 0;
  // THE SESSION'S HARDWARE PROFILE VIEW (the user, 2026-10-22): set when a song's SOURCE names one
  // (an FFX/PS2 import carries kPs2Profile — it plays on 48 voices/2 MB, not on the export target's
  // hardware); drives the VU cell count, the ARAM limit and label, and the SFC/PSX/PS2 button
  // highlight. Empty = follow the output driver exactly as before.
  std::optional<akseq::config::HardwareProfile> sessionProfile_;
  // The last voice mask this transport was given. Kept because the strip repaints only on a CHANGE, so it
  // cannot be read back as a live value — see soundingChannelCount.
  std::uint64_t channelMask_ = 0;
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
  bool reverbSoloed_ = false;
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
  QAction* selectAllAction_ = nullptr;
  QAction* selectNoneAction_ = nullptr;
  QAction* loopAction_ = nullptr;
  QAction* reverbAction_ = nullptr;
  QMenu* recentMenu_ = nullptr;
  QMenu* recentFileMenu_ = nullptr;
  QMenu* recentFolderMenu_ = nullptr;
  QMenu* recentSongMenu_ = nullptr;
  std::vector<std::string> recentFiles_;
  std::vector<std::string> recentFolders_;
  std::vector<akseq::config::Settings::RecentSongEntry> recentSongs_;
  bool suppressRecentRecording_ = false;
  // THE CALL SITE, COUNTED FOR `gate_song_info`. `recordRecentSong` itself returns early in a check run
  // (`suppressModals_`), so a gate can never verify persistence through the settings file; what it CAN verify
  // is that every ROM-song route reaches the recorder at all. That is the defect docs/210 fixed: six family
  // branches returned before the shared tail, so File > Open Recent > Songs stayed empty on Lufia and the
  // other synthesised-image families.
  std::size_t recentSongRecordCalls_ = 0;
  akseq::config::Settings::RecentSongEntry lastRecentSongRecord_{};
  void noteRecentSongRecord(const akseq::config::Settings::RecentSongEntry& entry);
  void recordRecentFile(const std::filesystem::path& path);
  void recordRecentFolder(const std::filesystem::path& folder);
  void recordRecentSong(const akseq::config::Settings::RecentSongEntry& entry);
  void clearRecentHistory();
  void rebuildRecentMenus();
  void openFileByPath(const QString& chosen);
  void openFolderByPath(const QString& chosen);
  void openRecentSongEntry(const akseq::config::Settings::RecentSongEntry& entry);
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
  // The catalogue a conversion maps INTO (FF7 in this build). Mapping dialogs score against this; the
  // sequencer's visible model, panel, track rows and score labels read `instrumentModel_` (the loaded game).
  akseq::config::InstrumentModel conversionTargetModel_;
  // THE FF8/FF9 INSTRUMENT STANDARD'S SOURCE DATA, kept from the import.
  //
  // The import's synthesized bank holds one program per (articulation, composed envelope) - the right shape
  // for PLAYBACK and a meaningless INSTRUMENT list for the tab. The importer already parses the song's real
  // instruments (sixteen key-split slots of regions, the direct arts, the key-indexed drum kit) and exposes
  // them as `SourceInstrumentSet`; this member is that set, kept for the session so the tab can show the
  // song's instruments and their FF8/FF9 fields instead of the conversion's internal programs.
  //
  // Null for every other driver, and cleared by `refreshFromModel` when the driver is not FF8/FF9 so a
  // song opened after an FF8 one cannot inherit its instrument list.
  std::shared_ptr<const akseq::codec::akao::SourceInstrumentSet> sourceInstruments_;
  // The importer's bank-program -> source-art table for `sourceInstruments_`, needed to resolve a region's
  // or record's ART to the synthesized bank program (sample id) that plays it.
  std::vector<int> sourceProgramArtIds_;
  // Push the source instrument model (when there is one) and the running output driver into the instrument
  // panel. Called from every load path through `refreshFromModel`, and from the driver Change dialog.
  void applyInstrumentPanelContext();
  // The loaded song's used articulation rows, and their hand-off to the Samples list. Recomputed after every
  // load/edit because a ProgramChange or note edit changes which library samples the song plays.
  void refreshInstrumentSampleUsage();
  std::int32_t playheadTick_ = 0;
  std::int32_t lastTick_ = 0;
  // WHERE PLAYBACK LAST STARTED. Stop returns here rather than to zero, so a stop after working on bar 40
  // does not throw the user back to the top. `markerSet_` is false until the first play, because returning
  // to a marker of 0 that was never set would be a rewind dressed up as a marker.
  std::int32_t playbackStartTick_ = 0;
  bool markerSet_ = false;
  QTimer* playTickTimer_ = nullptr;
  int meterPollDivider_ = 0;
  double lastPolledSnapBpm_ = -1.0;
  // THE ZOOM PUMP. A wheel click sets a target scale on the shared axis (TimelineScale::zoomToward);
  // this timer advances the glide while it runs and repaints through refreshTimelineScale, then stops
  // itself when the scale settles. Idle except during a zoom gesture.
  QTimer* zoomPumpTimer_ = nullptr;
  QElapsedTimer zoomPumpClock_;
  // The last glide's frame numbers, published through --report: the pump tick's cost (the state half
  // of a zoom frame; the panes' paints are reported separately by each pane).
  double zoomPumpLastMs_ = 0.0;
  double zoomPumpMaxMs_ = 0.0;
  int zoomPumpFrames_ = 0;
  void startZoomPump();
  std::string lastSoundingNote_;
  // The driver the current song is being edited under. A property of the SESSION, not of the sequence:
  // the format has no field for it, and pretending otherwise would mean writing an invented byte.
  //
  // TWO IDS, AND THEY ARE DIFFERENT FACTS — which is why there are two members now and not one. This one is
  // PROVENANCE: `openRom` stamps "ff4" and `openNesRom` stamps "ff1"/"ff2"/"ff3", because the Song Info
  // pane's engine badge and the export/mapping paths need to know what the music came from. It is not a
  // driver this build can play.
  std::string driverId_ = "ff7";
  // THE OUTPUT DRIVER LAST CHOSEN IN THE EXPORT DIALOG (docs/83 §6). The session driver seeds it; a
  // per-export override wins. `exportPsfTo` dispatches on it (ff7 = host-image patch, else the FF8/FF9
  // data writers).
  std::string psfOutputDriverId_ = "ff7";
  // AN EXPLICIT OUTPUT-TARGET CHOICE THAT MUST WIN OVER THE SOURCE-DRIVEN RULE FOR THE NEXT LOAD. The Song
  // List's output-driver combo (when the user moves it) and the headless `--output-driver` seam set it; the
  // next `openSong`/ROM/NES load consumes it in `applyOutputTarget`. Empty is the normal state: then a load
  // resolves its target from the song's own game. This is what keeps "load FF8 -> FF8 output" the default
  // without making the user's deliberate "write this FF7 song with the FF9 driver" impossible.
  std::string pendingOutputDriverId_;
  // THE DRIVER THE SEQUENCER IS IN — the Song Info pane's "Current Driver System" row, which its Change
  // button sets through `driver_change_dialog.h`. Only a `DriverStatus::Current` driver can be selected, so
  // this is always one this build can actually play, and `runningDriver()` resolves it before falling back.
  //
  // The user's report is what forced the split: an FF4 import showed "DRIVER MODE: FINAL FANTASY IV
  // [FUTURE]" while the build played it on the PlayStation driver, because one member was carrying both
  // meanings. Do not collapse them back.
  std::string currentDriverId_ = std::string(akseq::config::kDefaultDriverId);
  // THE LAST MIDI IMPORT'S CONVERSION REPORT (docs/151 §151.2). The core has always produced these
  // deterministic lines; before this round the UI discarded them, so every "counted and dropped" class was
  // invisible. Kept so the import modal / --report / Song Info can show what the import actually did.
  std::vector<std::string> lastMidiImportReport_;
  // ARRANGED FF8->FF7 MODE PLAYS THE HOST BANK ITSELF. The arrange branch of `applyMappingAnswer` rewrites
  // the converted sequence's baked program numbers to FF7 program numbers and leaves the host bank
  // (`flattened_`) as the bank in use; this flag tells `psfBankRewrite` that the image already carries the
  // arranged bank, so an export must not splice anything over it. It is only consulted for driver "ff8".
  bool arrangedOnHostBank_ = false;
  bool isNewSong_ = false;
  bool previewPlaying_ = false;
  // The preview material's PCM bytes, so the ARAM pane can report the PREVIEW's engine and footprint while a
  // GC/Wii/other native preview sounds over a session whose output target is a different machine (the user's
  // "why is the VU Meter saying Gamecube/Wii games are using the PS1 SPU ARAM").
  long long previewAramBytes_ = 0;
  // THE METER FEED'S OWN ACCOUNTING, for `--preview-song`. `channelMeterFeeds_` counts every call to
  // `updateChannelMeters` (the play timer increments it, so a count well above one proves the SHIPPED poll is
  // feeding during the preview); `previewFedMask_` keeps the mask that was fed while a preview was playing, so
  // "the strip was shown the preview's voices" is a value read back from the feeder rather than inferred from
  // a screenshot. Both are display-only diagnostics.
  long channelMeterFeeds_ = 0;
  std::uint64_t previewFedMask_ = 0;
  // WHETHER THE TARGET-BANK MAPPING HAS BEEN ATTEMPTED FOR THE CURRENT (song, target) PAIR. A SNES target
  // with a foreign source needs the target game's bank for BOTH playback (so it sounds like that game) and
  // the bake's percussion rows; `refreshFromModel` schedules `mapLoadedSongIntoOutputTarget` once per pair
  // and this flag is reset whenever the target changes.
  bool targetBankAutoAttempted_ = false;
  // THE ROW THE RUNNING PREVIEW WAS STARTED FOR. A driver change while a preview is playing must rebuild the
  // sandbox for the new target (the user's 2026-10-18 report: "when I'm previewing an FF7 song and then change
  // the music system driver manually, I expect the sound system output to change"), and the rebuild needs the
  // row the user clicked. -1 when no preview has been started this session.
  int previewRow_ = -1;
  // THE OUTPUT DRIVER THE LAST PREVIEW WAS BUILT FOR, kept so a check can say what the sandbox was asked to
  // sound like rather than only what happened (the Player's own policy/effect account is the other half).
  std::string previewTargetDriverId_;
  // THE DRIVER THE VU STRIP IS CURRENTLY DRESSED FOR, when a preview's hardware differs from the session's.
  // `updateChannelMeters` writes it from the preview target while the sandbox sounds (the user, 2026-11-05:
  // an ff7/ffx audition under a loaded SNES song must show the target's 24/48-cell view, not the session's
  // 8) and clears it on the first feed after the preview stops, which is what restores the loaded driver's
  // view — including when the Open modal is cancelled, because closing it stops the preview. Empty means the
  // strip is showing the session's own view.
  std::string previewMeterDriverId_;
  int previewMeterVoices_ = 0;
  // HEADLESS CHECK SEAM: the Song List dialog's output-driver combo cannot be clicked from a script, and a
  // check that set the target by a path the shipped lambda does not take would prove nothing (AGENTS §5).
  // The SHIPPED read is the `activeSongListDialog_` branch of `previewOutputDriverFor`; this member only
  // stands in for the combo while a check drives the same `previewPlaySong` through the Songs-tab click.
  std::string previewTargetDriverForCheck_;
  // WHAT THE EFFECT HALF OF THE TARGET DID, for the headless check: the chosen preset when an S-DSP echo
  // was built for the preview, else the converter's reason. Empty when the target is not an SNES one.
  std::string previewTargetEffectsReport_;
  // THE SOURCE PITCH LAWS THE PREVIEW BUILT ITS PLAYER WITH ('additive=/pmon=/wrap='), for the same headless
  // check. The preview used to set only the TARGET-side writes, so a native S-DSP document previewed with the
  // model's linear ramp and no slide-at-key-on - the user's "it plays fine when it's OPENED but not previewed".
  // Mutable because `applyPreviewOutputTarget` is const and this is a check report, not state.
  mutable std::string previewPitchLawReport_;
  // WHY A PREVIEW KEPT THE PLAYER, when its family has a native engine (docs/189 P5): the plan/renderer factory records the
  // refusal so the surfaces and a check can name it (empty when the native engine was built). This replaces "silently
  // auditioned a different engine" with a fact.
  std::string previewRendererRefusal_;
  bool draggingPlayhead_ = false;

  // SNES ROM support
  std::filesystem::path romPath_;
  std::vector<std::uint8_t> romBytes_;
  std::vector<akseq::codec::snes::SnesSongEntry> snesSongs_;
  int activeSnesSongIndex_ = -1;

  // ---- THE NINTENDO 64 SOURCE (docs/165-170, 2026-11-09) ---------------------------------------------
  // `n64Set_` is the loader-built set image the `n64` driver reads (`ui/n64_preview.h`); `n64Songs_` is its
  // Sequence-blob offer in table order; `activeN64SongIndex_` is the set index the session imported, which
  // is what the Song List's "[Active]" marker and a refresh hand back. A source switch leaves this state in
  // place but INERT: every list surface gates on `isN64SetOpen()`, which also requires `driverId_ == "n64"`,
  // so a stale set can never answer for another source's song (the FF1 catalogue defect docs/124 records).
  akseq::codec::n64::N64SetImage n64Set_;
  std::vector<akseq::ui::N64SongEntry> n64Songs_;
  std::filesystem::path n64SourcePath_;
  std::string n64SourceName_;
  std::string n64AbiName_;
  int activeN64SongIndex_ = -1;
  int activeN64SfxRow_ = -1;

  // ---- THE GAMECUBE / WII SOURCE (docs/194/195) -------------------------------------------------------
  // `gcSetBytes_` is the serialised GCJ1 set the `gc` driver reads; `gcSongTitles_` is its catalogue in the
  // driver's order; `gcActiveSongIndex_` is the document the session imported.
  bool openGcSource(const std::filesystem::path& path, int requestedSong, QString* error,
                    const QString& preferredDocument = QString(),
                    // TRUE INSTALLS THE SET AND IMPORTS NOTHING (the group-restore's first step): the
                    // same early return the interactive open takes when it raises the picker, minus the
                    // picker. The group open that follows picks its own member row.
                    bool installOnly = false);
  // A BARE GAMECUBE JAUDIO SEQUENCE (docs/194 §194.12): a `.bms` file is one document of an extracted tree, so
  // this finds the nearest ancestor that carries the tree's `.baa` bank and opens that tree with this file's own
  // name as the document to import. A `.bms` with no bank in its tree is refused by name - it cannot resolve
  // instruments, and opening it as a set would silently list nothing.
  bool openGcBmsFile(const std::filesystem::path& file, QString* error);
  bool loadGcImportedSong(akseq::driver::ImportedSong&& imported, std::string displayTitle,
                          std::string provenance, int songIndex, QString* error,
                          // TRUE WHEN THIS LOAD IS A CHANNEL-GROUP OPEN, so the recent-song entry the
                          // load records restores the group and not the member row (2026-12-07).
                          bool groupOpen = false);
  std::vector<std::uint8_t> gcSetBytes_;
  std::vector<std::string> gcSongTitles_;
  std::filesystem::path gcSourcePath_;
  // A WII "AudioRes" TREE LISTED BY PATH (docs/194 §194.23): its 74 streams are 715 MB, so they are not read into
  // a set image; each catalogue row is a file path and the bytes are read when the row is opened.
  std::filesystem::path gcAudioResRoot_;
  std::vector<std::filesystem::path> gcStreamPaths_;
  // THE SEQUENCED CUES OF A Wii AudioRes TREE (docs/194 §194.23): JaiSeq.arc names each cue and its bank is the
  // SMR.szs JAS2 container the app cannot read yet, so a cue row previews the STREAM of the same tune when one
  // exists and refuses by name when it does not. Empty path = no stream counterpart.
  struct GcCueRow {
    std::string title;
    std::filesystem::path streamPath;
  };
  std::vector<GcCueRow> gcCueRows_;
  int gcActiveSongIndex_ = -1;
  std::vector<std::string> gcImportReport_;
  // THE OPEN SET'S CATALOGUE (docs/194): the rows the song-list modal shows, kept so a picker click and a
  // Songs-tab click import the same document. `gcSongListModalRequests_` records that the open route asked
  // for the picker (the modal cannot run in a check run), exactly like the N64 route's counter.
  akseq::collection::SongCatalog gcCatalog_;
  int gcSongListModalRequests_ = 0;
  bool openGcSong(int songIndex, QString* error, bool previewOnly = false);
  // THE ROW'S OPEN VERB (2026-11-21). A stream row is not a sequence the GC driver can import, so it is
  // loaded as a two-track document: one long sample per channel (L and R), which is what the stream IS.
  // Every other row is the normal `openGcSong`. The Song List's Open button calls this; the sandbox preview
  // keeps calling `openGcSong(..., previewOnly = true)` so a preview never replaces the session.
  bool openGcSongAsDocument(int songIndex, QString* error);
  // ---- THE WII 2A03 CHANNEL GROUP (2026-12-06, the user's "Open Group") ------------------------------
  // Mega Man 9/10 store ONE song as FOUR BRSAR documents (`SEQ_<song>_S1/_S2/_TR/_NO`, one per NES channel),
  // so opening a row plays one channel. These answer, for a CATALOGUE ROW of the loaded set, whether it belongs
  // to such a group, which documents the group would consolidate, and open it: the import itself is
  // `codec::wii::importBrsarGroup` behind `ImportOptions::groupSequences`, and the load funnels through the
  // same `loadGcImportedSong` the single-document open uses. The song-list modal asks the first two to decide
  // whether to show its button and reads the third through `applyGroupOpenFromDialog`. Defined in
  // `wii_group_open.cpp`.
  [[nodiscard]] bool canOpenWiiGroup(int row) const;
  [[nodiscard]] QString wiiGroupDetail(int row) const;
  bool openWiiGroup(int row, QString* error = nullptr);
  // What the shell runs after the song-list modal is accepted with its Open Group button: the dialog's own row
  // and intent, so the modal path and the headless check share one body.
  bool applyGroupOpenFromDialog(SongListDialog& dialog, QString* error);
  // Install the group entry's source set without importing anything, then run the group open: the body
  // `openRecentSongEntry` uses for an entry whose `groupOpen` is set, and the check hook's second half.
  bool reopenWiiGroupFromSource(const std::filesystem::path& sourcePath, int row, QString* error);
  // Decode one AST/BRSTM stream and load it as the two-track document above. `songIndex` is the row's own
  // catalogue handle, so the opened row keeps its [Active] marker; -1 for a row addressed by path only.
  bool loadGcStreamDocument(const akseq::codec::gc::GcStream& stream, const std::string& streamName,
                            int songIndex, QString* error);
  // One stream file, decoded and previewed: shared by the Wii tree's Stream rows and by a cue row's stream.
  bool openGcStreamPath(const std::filesystem::path& streamPath, const std::string& labelOverride,
                        QString* error, bool previewOnly = false);
  [[nodiscard]] akseq::collection::SongCatalog gcCollectionCatalog() const;
  // HOW MANY TIMES THE N64 OPEN BODY ASKED FOR THE SONG-LIST PICKER. The modal itself cannot run in a
  // headless check run (it would block the run), so `openN64Rom` records the request before the
  // suppression test and `--selftest-n64` asserts the count: a shipped path that forgot the picker fails
  // the check (user report 2026-11-10: opening a miniUSF folder or a ROM did not open the picker).
  int n64SongListModalRequests_ = 0;
  // WHAT THE LOCAL-LIBRARY CACHE QUESTION DID for the last N64 source adopted ("asked, stored", "already
  // cached", "declined", "not asked (no bytes)"). The question is a modal, which a headless run must not raise,
  // so `--selftest-n64` asserts this string instead. The 2026-11-12 user report ("the N64 drivers are NOT
  // asking to cache the sound libraries") was a use-after-move: the guard tested `loaded.set.bytes` AFTER the
  // `std::move` into `n64Set_` had emptied it, so the question was never reached on ANY N64 open, and no test
  // could see it because the check-run path is silent by design.
  std::string n64CacheReport_;
  // THE LOADED SONG'S OWN BYTES when the family has no writer this build can emit (Conker, GoldenEye 007: the
  // compact-sequence dialect). Export uses them as a BYTE-EXACT native anchor for an UNEDITED document - the
  // bytes the cartridge itself plays - and refuses with a reason once the document has edits, because a
  // re-encode would need the compact-sequence writer this build does not have (docs/222).
  std::vector<std::uint8_t> n64NativeSequenceBytes_;
  // THE SET'S SOUND-EFFECT CATALOGUE (N7b): enumerated once when the set is installed, so the tab, the row
  // handling and the open path all take the same index space (`decodeN64SoundEffect` takes a position in
  // `rows`; the EngineIoUnenumerable summary row is kept but refuses by name, it has no document).
  akseq::codec::n64::N64SfxCatalogue n64SfxCatalogue_;
  bool n64MusyxOpen_ = false;
  std::vector<std::uint8_t> n64MusyxRomBytes_;
  std::vector<akseq::collection::CatalogSong> n64MusyxSfxRows_;
  std::string n64MusyxSourceReport_;
  std::shared_ptr<const akseq::codec::n64::MusyxEffects> musyxFx_;
  std::vector<std::string> n64ImportReport_;
  // THE HUB CARRIER'S OWN OUTCOME for the last N64 import (docs/189 item A): --selftest-n64 prints it and fails when
  // the carrier was not filled, so the contract point cannot silently regress.
  bool n64HubCarrierAttempted_ = false;
  std::string n64HubCarrierSummary_;
  // THE N64 SOURCE PRIORITY SIDE TABLES (docs/200 §200.17): kept on the shell so a hub re-projection from the
  // edited document can re-apply the source channel notePriority/releasePriority lane (the canonical model has
  // no priority operand, so the lane cannot come from the document projection itself).
  std::vector<akseq::codec::n64::N64Import::PriorityPoint> n64PriorityTimeline_;
  std::vector<int> n64ModelTrackChannel_;
  bool n64VelocitySquared_ = false;
  void applyStoredN64PriorityLane(akseq::hub::HubScore& score) const;
  // THE ONE ADOPTION BODY for an N64 import (a song or a sound effect — the codec returns the SAME
  // `N64Import` for both, docs/167 §167.7 rule 2): install the model, the bank (or the named degraded
  // preview-bank state), the report and the session's source identity. `songIndex`/`sfxRow` are the active
  // rows the Song List marks; one of them is -1. `provenance` is the report's `source:` line.
  bool loadN64ImportedSong(akseq::driver::ImportedSong&& imported, std::string displayTitle,
                           std::string provenance, int songIndex, int sfxRow, QString* error);
  [[nodiscard]] bool isN64SetOpen() const noexcept {
    return (driverId_ == "n64" && !n64Set_.bytes.empty() && !n64Songs_.empty()) ||
           (driverId_ == "n64musyx" && n64MusyxOpen_ && !n64MusyxRomBytes_.empty() &&
            !n64Songs_.empty());
  }
  [[nodiscard]] bool isN64MusyxOpen() const noexcept {
    return driverId_ == "n64musyx" && n64MusyxOpen_ && !n64MusyxRomBytes_.empty();
  }
  // Install a loaded source's set state (the loader's offer) without importing anything: `openN64Rom` and the
  // headless entry point share this so the two cannot install different state. Returns false with a sentence
  // when the source is not one this build can hold.
  bool adoptN64Source(akseq::ui::N64LoadedSet&& loaded, const std::filesystem::path& path,
                      QString* error,
                      std::optional<akseq::codec::n64::N64SfxCatalogue> precomputedSfx = std::nullopt);
  // Clear the open-source state (bytes kept nowhere: the document belongs to the load that set it). Called
  // by `openN64Rom` before it installs a new set; the other routes leave it inert via `isN64SetOpen`.
  void clearN64SourceState();

  // =============================================================================================
  // THE SOUND-EFFECT TAB AND ISO SOURCES (docs/124, 2026-10-22)
  // =============================================================================================
  //
  // Every ROM/ISO collection is TWO lists, and the shell reaches the selected row through the list's
  // catalogue (`collection::SongCatalog`) rather than through the raw row number: the row carries
  // `kind` and `sourceIndex`, so "music row 3" and "effect row 3" can never be confused - the defect a
  // shared row number would invite. The members below are the per-collection state the markers and the
  // decode dispatch need; the catalogues themselves are rebuilt from the open source on demand
  // (`nesCollectionCatalog`/`snesCollectionCatalog`/`isoCollectionCatalog`) so there is no second copy
  // to keep in step.
  int activeNesSfxRow_ = -1;   // local row of the loaded effect in the NES effects list, -1 = none
  int activeSnesSfxRow_ = -1;  // the same for a SNES ROM's effects list
  // STANDALONE `.spc` RESIDENT SOUND EFFECTS (docs/252): KonamiSnes (Contra III 93, Dracula X 77)
  // and Konami N-SPC (SCIV 109, TMNT IV 48) carry resident SFX tables inside ARAM even without a ROM.
  struct SpcResidentSfxEntry {
    int index = 0;
    std::string title;
    std::uint16_t headerAram = 0;
    bool isNinSpc = false;
  };
  std::vector<std::uint8_t> spcResidentSfxBase_;
  std::vector<SpcResidentSfxEntry> spcResidentSfx_;
  std::string spcResidentSfxDriverId_;
  std::string spcResidentSfxSourceName_;
  int activeResidentSfxRow_ = -1;
  [[nodiscard]] akseq::collection::SongCatalog spcResidentSfxCatalog() const;
  // ISO SOURCES (docs/124 W4). `isoScan_` is the whole offer read from the disc, cached for the session:
  // the scan reads every file once, so a per-row preview must not re-walk the image. `isoDiscPath_` is the
  // image it came from. The two active rows are the loaded music/effect rows for the "[Active]" marker.
  std::filesystem::path isoDiscPath_;
  akseq::codec::psx::Ff7DiscScan isoScan_{};
  // THE SNTp DISC FLAVOUR (FF6 PSX / Chrono Trigger PSX, 2026-10-26). A disc image of these games carries
  // its songs as SNTp overlays rather than FF7 AKAO sequences, and the Chrono Trigger PSX disc also carries
  // the SNES cartridge itself in ROM.BIN. `sntpIsoScan_` is that offer; `sntpIsoCatalog_` is the PAIRED
  // list built when the disc is opened (the SNES original directly above its PSX conversion so the two can
  // be played back to back), and `sntpIsoRowRefs_` maps each catalogue row to the family entry it opens.
  akseq::codec::psx::SntpIsoScan sntpIsoScan_{};
  akseq::collection::SongCatalog sntpIsoCatalog_{};
  enum class IsoRowFamily : std::uint8_t { Ff7 = 0, SntpPsx = 1, SntpSnes = 2 };
  struct IsoRowRef {
    IsoRowFamily family = IsoRowFamily::Ff7;
    int index = -1;
  };
  std::vector<IsoRowRef> sntpIsoRowRefs_;
  // The embedded cartridge, extracted from the disc at open time (never shipped): its bytes, its song list
  // in the existing SNES row shape, and the registry id the SNES route stamps on the document.
  std::vector<std::uint8_t> sntpIsoSnesRom_;
  std::vector<akseq::codec::snes::SnesSongEntry> sntpIsoSnesSongs_;
  std::string sntpIsoSnesDriverId_;
  int activeIsoMusicRow_ = -1;
  int activeIsoSfxRow_ = -1;
  [[nodiscard]] bool isIsoDiscOpen() const noexcept {
    return (isoScan_.isFf7 && !isoScan_.songs.empty()) ||
           (sntpIsoScan_.isSntp && !sntpIsoScan_.songs.empty());
  }
  // THE THREE CATALOGUES. Music rows come from the same tables the lists always used; effect rows from
  // the family's own detection call. Both empty = "nothing detected", which the effects tab says rather
  // than inventing rows.
  [[nodiscard]] akseq::collection::SongCatalog nesCollectionCatalog() const;
  [[nodiscard]] akseq::collection::SongCatalog snesCollectionCatalog() const;
  [[nodiscard]] akseq::collection::SongCatalog isoCollectionCatalog() const;
  [[nodiscard]] akseq::collection::SongCatalog n64CollectionCatalog() const;
  // THE SELECTED ROW ON WHICHEVER SURFACE IS CURRENTLY ASKING. The modal wins when it is open (it is the
  // surface the user clicked), else the persistent sidebar tab. Null in folder mode, which has no
  // catalogue - the folder branch keeps its path-indexed behaviour.
  [[nodiscard]] const akseq::collection::CatalogSong* selectedCatalogSong() const;
  // DECODE AN EFFECT / ISO ROW AND OPEN IT LIKE A SONG (docs/124 D3). Each lands in the same document
  // and player the music path uses, so the sequencer, editors and transport cannot tell them apart.
  bool openNesSoundEffect(int sfxIndex, QString* error = nullptr);
  bool openSnesSoundEffect(int sfxIndex, QString* error = nullptr);
  // AN EFFECT IS NOT A SONG: it plays ONCE (the user: "gemini stupidly thought sound effects should be
  // looping when they should not be"). The public openers below call their `<family>Impl` and then apply this
  // policy AFTER the load, because the load rebuilds the Player with the loop options' defaults and re-reads
  // the document's loop marks. The marks themselves stay visible in the Markers tab; playback never wraps.
  void applySoundEffectPlaybackPolicy();
  bool openNesSoundEffectImpl(int sfxIndex, QString* error = nullptr);
  bool openSnesSoundEffectImpl(int sfxIndex, QString* error = nullptr);
  bool openN64SoundEffectImpl(int sfxIndex, QString* error = nullptr);
  bool openIsoSong(akseq::collection::SongKind kind, int sourceIndex, QString* error = nullptr);
  bool openIsoSongImpl(akseq::collection::SongKind kind, int sourceIndex, QString* error);
  // ONE ROW OF THE SNTp DISC'S PAIRED CATALOGUE. The PSX family decodes a disc overlay into the ordinary
  // PSF document path; the SNES family opens the embedded cartridge's own song through the existing ROM
  // route. Kept beside `openIsoSong` so a row family is one switch, never a scattered condition.
  bool openSntpIsoSong(akseq::collection::SongKind kind, int sourceIndex, QString* error);
  // READ A DISC IMAGE AND RAISE ITS SONG LIST. Not a load: like `openNesRom`/`openRom` it inspects and
  // opens the picker without touching the loaded document until a row is accepted.
  void openIsoDisc(const std::filesystem::path& discPath);
  // Clear whichever disc source is open (FF7 or SNTp) and every cached thing derived from it. ONE place,
  // because a source switch has to leave no stale catalogue answering for the new source.
  void clearIsoSourceState();
  // Build the SNTp disc's paired offer: extract the embedded cartridge (when present), list its SNES songs
  // through the existing driver registry, and pair them with the scan's PSX rows by normalised title.
  void buildSntpIsoOffer(const std::filesystem::path& discPath);
  // The image an ISO document was assembled from (docs/124 W4): the synthetic flattened program whose
  // 0x801d0000 slot holds the sequence and whose INSTR tables build the bank. Kept so the panes that
  // read `flattened_` see the song's own image while an ISO row is loaded.
  int activeSnesSfxIndexForCheck() const { return activeSnesSfxRow_; }
  std::map<int, int> rememberedSnesMapping_;
  // THE MAPPING-MODAL DECISION OF THE LAST SNES IMPORT (docs/86's translation-controller rule, extended to
  // FF4/FF5/FF6 by the user's 2026-10-18 report). Recorded rather than inferred: a modal that is correctly
  // NOT shown and a modal that was forgotten to be shown look identical from the outside, so the headless
  // surfaces print this line.
  std::string snesMappingDecision_;
  // FF4'S OWN INSTRUMENT NAMES, BY SAMPLE ID, for the arrangement's track rows.
  //
  // The two vocabularies are keyed differently and that is the whole bug this member exists for:
  // `FF4SNES/names.json` is keyed by the FF4 SAMPLE ID (ids 1..22, plus 100..106 for the boot SFX) while the
  // converted sequence carries FF7 PROGRAMS, and the FF7 catalogue is a third list keyed by program. Naming
  // an FF4 import's rows from the FF7 catalogue therefore labels the wrong instrument - the user: "showing
  // crash when phh should show, playing kick when hsnare should show, showing hsnare when ff4's hkick
  // should show" - because FF4's phh is id 17, hsnare 14, hkick 15, crash 16, and FF7's crash is program 65.
  // Loaded once in `refreshFromModel` for an FF4 import, empty for everything else.
  std::map<int, std::string> ff4InstrumentNames_;
  // THE TRANSPOSE THE USER SET, REMEMBERED LIKE THE MAPPING. The modal returns both maps and this one was
  // read and dropped, so every row's transpose was lost before the decode even ran - the same shape of
  // defect as the discarded Replace Soundbank flag beside it. Lives next to the mapping because the two are
  // decided together and are handed to the converter together.
  std::map<int, int> rememberedSnesTranspose_;
  int rememberedSnesReverb_ = -1;
  // THE N-SPC SESSION TABLES (docs/132 section 4): the decode's program maps, which the playback
  // bridge's stored options point at. Owned here because every later `playback_.load` of an
  // N-SPC document re-bridges through them without re-decoding.
  std::vector<std::int32_t> snesNinSpcProgramMap_;
  std::vector<std::int32_t> snesNinSpcSlotMap_;
  // The decode's note tables, owned for the same reason: the bridge stores spans into them and
  // every later `playback_.load` reads them after this route has returned.
  std::array<std::int16_t, 256> snesNinSpcLogicalForByte_{};
  std::array<std::uint8_t, 21> snesNinSpcPanTable_{};
  std::array<std::uint8_t, 16> snesNinSpcVolumeTable_{};
  // THE SUZUKI SESSION TABLES (docs/134 section 6): the BANK's true row maps (programs and kit
  // note indices), which the Suzuki playback bridge's stored options point at — same ownership
  // rule as the N-SPC pair above.
  std::vector<std::int32_t> snesSuzukiProgramMap_;
  std::vector<std::int32_t> snesLufiaProgramMap_;
  std::vector<akseq::codec::snes::LufiaSong::PercEntry> snesLufiaPercussion_;
  std::vector<std::int32_t> snesLufiaPercRow_;
  std::vector<std::int32_t> snesSuzukiKitMap_;
  // THE MEASURED KIT STATE the bridge reads per hit (SuzukiBankMaps' zero-page kit).
  std::vector<std::int32_t> snesSuzukiKitKey_;
  std::vector<std::int32_t> snesSuzukiKitVolume_;
  std::vector<std::int32_t> snesSuzukiKitPan_;
  std::vector<std::int32_t> snesSuzukiProgramVolume_;
  // When true the mapping modal is skipped and the scorer's suggestions are used directly. Set by
  // `openSnesSongForCheck(..., autoMap = true)`; false everywhere else, so a click still asks.
  bool snesAutoMap_ = false;
  // Set once from main() when any check flag is present: the song-list modal must not block a
  // headless run (see `setSuppressModals`).
  bool suppressModals_ = false;
  bool allowLoadingProgressWhileModalsSuppressed_ = false;
  int loadingProgressInvocations_ = 0;
  QString lastLoadingProgressTitle_;
  QString lastLoadingProgressDetail_;

  [[nodiscard]] bool allowLoadingProgress() const noexcept {
    return isVisible() && (!suppressModals_ || allowLoadingProgressWhileModalsSuppressed_);
  }

  template <class Fn>
  auto runWithLoadingProgress(const QString& title, const QString& initialDetail, Fn&& work)
      -> std::decay_t<decltype(work(std::declval<akseq::ui::LoadingProgressReporter&>()))> {
    ++loadingProgressInvocations_;
    lastLoadingProgressTitle_ = title;
    lastLoadingProgressDetail_ = initialDetail;
    return akseq::ui::runWithLoadingProgress(this, theme_, !allowLoadingProgress(), title,
                                             initialDetail, std::forward<Fn>(work));
  }
  // WHY THE FF8/FF9 MAPPING MODAL WAS OR WAS NOT SHOWN ON THE LAST LOAD, as one printable line.
  //
  // THE USER'S QUESTION, 2026-10-18: "why is the mapping modal popping up when an input driver imports
  // music for an output driver that matches? it shouldn't need to right?" They are right, and the reason is
  // that the modal maps the source's instruments onto the FF7 project's programs — a DOWNGRADE affordance.
  // Now that an FF8/FF9 song auto-targets its own writer (docs/86), a matching source/target has nothing to
  // map and the modal is skipped; it still appears when the target IS the FF7 driver. This member records
  // the decision `openSong` made so `--selftest-ui` can assert it without a screenshot (a headless run
  // suppresses modals anyway, so "it didn't block" proves nothing on its own).
  std::string lastMappingModalDecision_ = "none";
  // THE MODAL'S "Replace Soundbank" CHOICE. It used to be set by the dialog and then thrown away, so the
  // button did nothing an "Apply Mapping" did not. It now selects the bank the import plays through.
  bool replaceSnesBank_ = false;
  // WHICH OF THE MODAL'S TWO ACCEPT PATHS WAS TAKEN, for a source whose modulators have to travel or be
  // replaced. The modal's two buttons already say what the user described -- "Convert Original" carries the
  // source's own LFO, "Arrange to Driver" keeps the target's -- and this is the flag that makes them differ.
  // Only the FF6 converter reads it (`SnesImportOptions::arrange`); FF4 and FF5 ignore it, which is a fact
  // about their sources rather than a silent failure.
  bool snesArrange_ = false;
  // One printable line about the bank that was built, for `snesImportReport`.
  std::string snesBankDetail_;
  // What the last PSF export did to the image - the splice's numbers, recorded by `psfBankRewrite` and
  // printed by `psfExportForCheck`. "Which bytes did the file end up with" is the question, so the
  // answer is a number rather than a claim that it worked.
  std::vector<std::string> psfExportDetail_;
  // TAGS THE EXPORT DIALOG COLLECTED, WAITING FOR THE NEXT PSF WRITE, AND CLEARED BY IT.
  //
  // SET-AND-CONSUME RATHER THAN A STICKY SETTING, because a latch is this project's recorded failure mode:
  // `snesMappingLatch_`/`replaceSnesBank_` both leaked a choice from one import into the next, and one of them
  // was documented as "pressing Replace Soundbank once left it true for every song afterwards". These are
  // written in `onExportDialog` immediately before the PSF branch runs and cleared inside `exportPsfTo`, so a
  // menu-driven export (which never visits the dialog) sees them empty and falls back to the song's own facts.
  QString psfTagTitle_;
  QString psfTagArtist_;
  QString psfTagComment_;
  double psfTagLengthSeconds_ = -1.0;
  double psfTagFadeSeconds_ = -1.0;
  bool psfExportSelfContained_ = false;
  // THE MAPPING-LATCH PROBE. `snesMappingProbe_` makes the mapping step record that it WOULD have asked
  // instead of exec()ing the modal (a script cannot click one), and the two counters are what
  // `snesMappingLatchReport` asserts: how many times it asked, and how many remembered mappings were
  // sitting there at the moment it did (the leak).
  bool snesMappingProbe_ = false;
  int snesMappingAsks_ = 0;
  int snesMappingLeaked_ = 0;

  // =================================================================================================
  // MAPPING INTO THE SELECTED OUTPUT DRIVER'S OWN SAMPLES (the user's 2026-10-18 report)
  // =================================================================================================
  //
  // "all music that's imported maps to FF7 samples only for the FF4 5 and 6 drivers. What I'm expecting for
  // that, if I import an FF7 song into FF4, I expect the FF4 samples to be playing as the output to be
  // mapped to, NOT FF7. If samples don't exist then we need to add to the drop down list 'Import from
  // input'..."
  //
  // So when a session song's output target is another music system, the modal is offered with THAT driver's
  // bank as its OUTPUT column, and the accepted mapping is turned into a playback bank whose program map
  // points each source program at the chosen target articulation.
  //
  // THE USER'S 2026-11-12 RULE: this is not a SNES-writer feature any more. EVERY registered output driver
  // except Impulse Tracker ("that isn't technically a game") resolves its own target library through
  // `akseq::ui::resolveTargetLibrary` (ui/target_library.h) - the local library cache, then the app's
  // game-data folders, then a NAMED refusal - so every input driver can be mapped onto every output driver.
  // `targetBankForMapping` is the shell's thin adapter over that resolver.
  [[nodiscard]] akseq::ui::TargetLibraryChoice targetBankForMapping(const std::string& targetDriverId) const;
  // THE RESOLVED TARGET LIBRARY, cached for the session's (song, image) state: resolving ffx/n64/ct reads
  // and parses game data, and a driver change or a modal re-offer must not pay for it twice. The cache key
  // carries the project image's hash and the song folder (see `targetBankForMapping`), so it cannot answer
  // for a different document; `mutable` because the adapter is a const question ("what IS this target's
  // library?") whose memoisation is not a visible state change.
  mutable std::map<std::string, akseq::ui::TargetLibraryChoice> targetLibraryCache_;
  // Offer the mapping modal for the LOADED song against the OUTPUT TARGET's own library, then put the
  // accepted mapping in force for playback: the bank's program map points each mapped source program at its
  // chosen target articulation, and the Player is reloaded with it. Returns true when a mapping was applied.
  // When modals are suppressed (a headless check) the modal is CONSTRUCTED, its suggestions (plus one
  // "Import from input" on the first row) are applied, and the evidence is stored in
  // `targetBankModalListing_` / `targetBankImportLines_` - so the check drives the real path instead of a
  // hand-built dialog.
  // `importSampleFromInput` is false for an AUTOMATIC (non-user) binding: the modal's suggestion pass is
  // used to choose the rows, but the imported-sample action is a user gesture and its transcode stalled a
  // headless auto-bind (2026-10-18), so the automatic path skips it and maps onto the target bank's own rows.
  bool mapLoadedSongIntoOutputTarget(const char* reason, bool importSampleFromInput = true,
                                     bool convertOriginalAnswer = false);
  // THE ONE PLACE THAT DECIDES WHETHER THE MAPPING IS OFFERED, called at the end of every load path and by
  // `onDriverChange`. It records its decision in `lastMappingModalDecision_` (printed by `--selftest-ui`
  // and the mapping matrix) and does nothing for a same-system pair (the translation-controller rule) or the
  // Impulse Tracker output (the user's stated exception). `legacyImportAlreadyMapped` is true on a load
  // whose source's own modal already mapped into an ff7 target, so the user is not asked twice; a driver
  // change passes false because changing the target is a new translation question.
  bool maybeOfferTargetLibraryMapping(const char* reason, bool legacyImportAlreadyMapped = false);
  // Set by mapLoadedSongIntoOutputTarget / maybeOfferTargetAdaptation when the user explicitly
  // cancels the modal so `onDriverChange` can stop further conversion prompts and revert cleanly.
  bool targetBankModalCancelled_ = false;
  bool adaptationModalCancelled_ = false;
  // Headless test seam: simulate user cancelling the conversion modal during a driver change.
  bool cancelNextDriverModalForCheck_ = false;
 public:
  void setCancelNextDriverModalForCheck(bool cancel) noexcept { cancelNextDriverModalForCheck_ = cancel; }
 private:
  // ---- THE "CONVERT ORIGINAL" PATH (the user's 2026-10-19 rule, widened 2026-11-13) -----------------
  //
  // "When opening an FF7 song in FF4's driver ... EXPECTED: the song should open up in the sequencer, and
  // replace the entire FF4 sample library with the FF7 sample library converted to BRR. The music should be
  // playing in FF4 driver mode meaning all sounds should have ADPCM converted to GAIN using our table as a
  // reference."
  //
  // The modal's Convert Original button (and only it - Arrange to Driver still maps onto the target game's
  // palette) means: KEEP THE SOURCE'S OWN SAMPLES and let the target writer carry them. Which writers can
  // carry a kept bank is the shared rule `akseq::ui::targetCarriesConvertedSourceBank`: the SNES AKAO
  // writers (used samples transcoded to BRR), ff7 (bank spliced into the host image), ff9 (the bank's own
  // collection embedded in the PSF) and ffx (the bank transcoded into the WD bank). ff8 and n64 cannot, and
  // the modal does not offer the button for them.
  //
  // For a SNES target the source bank is augmented with the song's drum-kit records as named percussion
  // articulations (the shared drum bake needs rows to map a kit record onto) when the SOURCE is not already
  // a SNES bank, then loaded so `Playback::load` bakes the target driver's own rules onto it (the FF4 GAIN
  // envelopes through the shared conversion matrix, not a hardcoded copy). A SNES -> SNES cross conversion
  // keeps the source bank unchanged and lets the target bake translate it. For the PlayStation targets the
  // source bank (already PSX-ADPCM for every importer) is loaded verbatim and the writer carries it.
  //
  // Returns true when the converted bank is in force. `reason` names the caller for the summary line.
  bool convertLoadedSongToTarget(const char* reason, bool preservePreAppliedEdits = false);
  // THE MAPPING MODAL'S CONSOLIDATION ANSWER, applied to the editing model before any bank is built or the
  // Player reloaded. The user's 2026-10-19 report: an FF7 song with more tracks than the S-DSP's eight voices
  // must offer "consolidate any tracks it can to 8 tracks then truncate the rest" ON THE MAPPING MODAL, not
  // only in the export warning. Returns true when the track list changed; the status line uses the same
  // `status.export.limit.consolidated` sentence the export modal uses, so the two cannot disagree.
  bool applyTrackConsolidation(int budget, const char* reason);
  // The consolidation budget a HEADLESS accept (`convertOriginalAnswer`) should use: the interactive modal
  // reads its checkbox, and a script cannot click, so the check sets this before calling the same function.
  // 0 = leave the track list alone.
  int snesConsolidateBudgetForCheck_ = 0;
  // The FF7/FF8/FF9 bank the LOADED document carries, captured at load time (before any target-bank mapping
  // replaced the playback bank). Null for a song with no source sample set of its own.
  std::shared_ptr<const akseq::play::AkaoBank> loadedSourceBank_;
  // Pristine pre-conversion source bank captured before Sample-to-FM replaces
  // `loadedSourceBank_`, tagged with the song identity so reopening Samples to FM
  // always restores original un-quantized samples for re-conversion while a newly
  // loaded song never inherits an older song's samples.
  std::shared_ptr<const akseq::play::AkaoBank> originalSampleSourceBank_;
  std::shared_ptr<const akseq::play::AkaoBank> sampleToFmConvertedBank_;
  QString originalSampleSourceSongPath_;
  std::string originalSampleSourceDriverId_;
  // User-configured FM-to-Sample conversion plan and resulting baked bank/envelopes for the current song.
  std::optional<akseq::codec::genesis::GenesisBankBakePlan> customFmBakePlan_;
  std::shared_ptr<const akseq::play::AkaoBank> customFmBakedBank_;
  std::map<std::size_t, akseq::config::TrackerEnvelope> customFmEnvelopes_;
  // SNAPSHOT OF THE SOURCE DOCUMENT BEFORE ANY TARGET-DRIVER ARRANGE TRANSPOSE MUTATES `seq_`, so
  // re-opening the mapping modal, changing transpose, or switching to Convert Original always starts from
  // the un-transposed source pitches rather than compounding semitone shifts.
  bool hasUnarrangedBase_ = false;
  akseq::codec::akao::Sequence unarrangedBaseSeq_;
  akseq::hub::HubScore unarrangedBaseHubScore_;
  bool unarrangedBaseHubAttempted_ = false;
  bool unarrangedBaseHubDivergent_ = false;
  // THE DOCUMENT THE STORED BASE BELONGS TO. `captureOrRestoreUnarrangedBase` REPLACES `seq_` and the hub
  // carrier with this base, and `onDriverChange` calls it on every output-driver change, so a base captured
  // for ANOTHER document must never be restored. Measured 2026-12-06 (gate_song_info [F]): a GameCube song
  // adapted on a driver change left its base armed, a New Song did not clear it, and the next driver change
  // put the GameCube song's sequence (and title) back on screen - the user's "it takes the sequence from a
  // previously loaded song". The identity is the song path plus the source driver, both of which every load
  // path replaces.
  QString unarrangedBaseSongPath_;
  std::string unarrangedBaseDriverId_;
  // Test-seam transpose overrides (program -> semitones) applied on top of modal values during headless
  // checks.
  std::map<int, int> arrangeTransposeOverrideForCheck_;
  void clearUnarrangedBase() noexcept;
  void captureOrRestoreUnarrangedBase();
  void auditionAdaptedSample(const akseq::play::AkaoBank& sourceBank, std::size_t artIdx,
                             const std::string& target,
                             const akseq::hub::SampleOptimizationOptions& sampleOpts);
  bool maybeAdaptHubForTarget(akseq::hub::HubScore& hubScore,
                              std::shared_ptr<const akseq::play::AkaoBank>& bank,
                              const std::string& target, bool interactive, bool forceDialog);
  bool applyAdaptedHubToSession(akseq::hub::HubScore adaptedHub,
                                std::shared_ptr<const akseq::play::AkaoBank> adaptedBank,
                                const std::string& target, bool bankOptimized);
  void maybeOfferTargetAdaptation(const char* reason);
  akseq::hub::AdaptationOptions lastAdaptationOptions_;
  bool hasLastAdaptationOptions_ = false;
  bool targetAdaptationApplied_ = false;
  bool adaptationOfferedInCurrentChange_ = false;
  // One scheduled Sample-to-FM auto-open at a time: a load that reaches BOTH the pre-show helper
  // and the visible mapping offer must not open two workbenches.
  bool sampleToFmAutoOpenScheduled_ = false;
  std::string lastAdaptationModalDecision_;
  std::vector<std::string> adaptationReport_;
  static std::size_t applyProgramTransposeToSequence(akseq::codec::akao::Sequence& seq,
                                                     const std::map<int, int>& transpose,
                                                     const akseq::codec::akao::Sequence* bridgedSeq = nullptr);
  // The converted source bank in force, the writer it was baked for, the one printable summary, and how
  // many drum rows were appended. Reset by every load and by a driver change that leaves the pair.
  std::shared_ptr<const akseq::play::AkaoBank> convertedSourceBank_;
  std::string convertedTargetDriverId_;
  std::string convertedBankSummary_;
  int convertedBankDrumRows_ = 0;
  bool sourceConvertActive_ = false;
  // THE MAPPING MODAL'S CONSOLIDATION LINE, when the answer asked for one ("13 -> 8 track(s); N kept, M
  // dropped"). Empty when no consolidation happened. Printed by `convertReport`, so the export report and
  // the modal's answer describe the same track list.
  std::string convertedConsolidationSummary_;
  // THE KIT RECORDS THE CONVERTED BANK WAS BUILT FROM (source articulation and record key per row), copied
  // out of `buildSongDrumBank` so the check can assert the baked drum notes carry the keys the native Player
  // would have used - the user's "Track 5 alternates Tom high/rsnare when it should be ohh/chh" report.
  std::array<int, 12> convertedDrumRecordKeys_{};
  std::array<int, 12> convertedDrumRecordArticulations_{};
  // The `.8CT` file this session was opened from (or last saved to), for the Save entry's default path.
  QString projectPath_;
  bool projectEmbedSamples_ = true;
  QAction* embedSamplesAction_ = nullptr;
  bool autosaveEnabled_ = true;
  int autosaveIntervalMinutes_ = 10;
  QTimer* autosaveTimer_ = nullptr;
  QTimer* recoveryDebounceTimer_ = nullptr;
  bool recoveryCleanlyCleared_ = false;
  void configureAutosaveTimer();
  void scheduleRecoverySnapshot();
  void writeRecoverySnapshotNow();
  void performAutosaveTick();
  // The playback window the document declared, kept so a reload (target change / Convert) preserves the
  // song's own end rather than silently looping the whole control flow.
  double loadedPlaybackSeconds_ = 0.0;
  double loadedFadeSeconds_ = 0.0;
  // The facts about the converted state, one line each, for `--report` and `convertSelfTest`.
  [[nodiscard]] std::vector<std::string> convertReport() const;
  // Build the TARGET-BANK modal for the loaded song against `choice`, shared by the mapping path and the
  // `--shot-dialog map` photograph so the two cannot show different dialogs. Null when nothing can be built.
  std::unique_ptr<class InstrumentMappingDialog> buildTargetBankMappingDialog(
      const akseq::ui::TargetLibraryChoice& choice);
  /// THE SOURCE SONG'S MAPPING ROWS, captured once per load. The landed model of an N-SPC/Suzuki/Lufia
  /// import carries no 0xA1 events (its dialect is bridged for playback), so the rows can only be read from
  /// the playback sequence BEFORE the first target mapping replaces it. `programsUsedBySequence` caches the
  /// first non-empty answer for the loaded source here, keyed by source id, so every later pair in a matrix
  /// sweep sees the same rows. Mutable because the row question is a const one whose memoisation is not a
  /// visible state change.
  mutable std::vector<int> loadedSourcePrograms_;
  mutable std::string loadedSourceProgramsDriver_;
  // The song identity the rows above were captured for, so a second song from the same driver cannot reuse
  // the previous song's row set.
  mutable std::string loadedSourceProgramsSong_;
  // The programs the loaded sequence changes to, which are the modal's rows for an FF7-source song.
  [[nodiscard]] std::vector<int> programsUsedBySequence() const;
  // The loaded song's used articulation rows in the bank/program namespace the sequence names.
  [[nodiscard]] std::vector<int> usedSampleIdsForSong() const;
  // One line per fact about the last target-bank mapping attempt, for `snesMappingLatchReport`/`--report`.
  std::vector<std::string> targetBankMappingReport() const;
  // The bank the last accepted mapping built (program map -> target articulations), or null.
  std::shared_ptr<const akseq::play::AkaoBank> targetBankPlaybackOverride_;
  std::map<int, int> mappedTargetArticulations_;  // source program -> target articulation index
  std::string targetBankMappingSummary_;
  std::string targetBankFallbackDetail_;
  bool targetBankModalOffered_ = false;
  bool targetBankMapApplied_ = false;
  std::filesystem::path targetBankImagePath_;
  std::string targetBankImageKind_;
  bool targetBankImageIsSuppliedBase_ = false;
  std::vector<std::string> targetBankModalListing_;
  std::vector<std::string> targetBankImportLines_;

  void openRom(const std::filesystem::path& romPath);
  // WHY THE LAST `openRom` REFUSED, in the shell's own words, or empty if it did not.
  //
  // `openRom` returns void and reports through the status bar, so `openSnesRomForCheck` could only see
  // "the song list did not grow" and substituted its own generic sentence. For an FF5 ROM that
  // sentence was both wrong-sounding and unhelpful: the file is fine, the GAME simply stores no song
  // table. This carries the real reason so the check prints what a user reads.
  std::string romRefusal_;
  // TRUE WHEN THE OPEN ROM IS FINAL FANTASY V. Its songs come from a generated table rather than from
  // the ROM's own catalogue, because FF5 stores no song table, so the import path has to know which
  // kind of entry it is holding.
  bool ff5RomMode_ = false;
  // CARTRIDGE MODE FOR SD2/SD3/SMRPG (docs/133/134): -1 = not in this mode, otherwise the
  // akseq::codec::snes::SnescartGame ordinal. Set by openRom's content probe; openSnesSong
  // synthesises the chosen song's SPC and hands it to the ONE snapshot path, exactly as
  // ff5RomMode_ does with buildFf5SpcFromRom. Kept as an int so shell.h needs no codec include.
  int snescartRomGame_ = -1;
  // NEVERLAND SNES (LUFIA 1 / LUFIA 2 / ESTPOLIS DENKI 1 / 2) CARTRIDGE MODE (docs/179):
  // -1 = not in this mode; 1 = Lufia 1; 2 = Lufia 2.
  int lufiaRomVersion_ = -1;
  std::vector<std::string> lufiaSongSubtitles_;
  // RADICAL DREAMERS' HEADERLESS CARTRIDGE (docs/137): true when openRom identified the image structurally
  // (the BSGAME driver's own command-length table). Its songs are the game's 24 records listed in fixture
  // order; openSnesSong synthesises the chosen song's `.spc` from the cartridge and hands it to the ONE
  // snapshot path, exactly as ff5RomMode_/snescartRomGame_ do. A bool (unlike snescartRomGame_'s int)
  // because there is exactly one RD image, and the id `rd` already names its driver.
  bool rdRomMode_ = false;
  // THE N-SPC CARTRIDGES (docs/132 §9), after the user's request (2026-10-25): "make the N-SPC
  // drivers be able to load music and sound effects from the roms". ONE probe answers which of the
  // family's cartridges `openRom` holds (ActRaiser / ActRaiser 2 / Super Mario World) and carries the
  // per-game probe the builders need; nothing downstream branches on a filename or a game guess.
  // `game == None` means the image is not an N-SPC cartridge. Its music AND its sound effects are
  // listed from this probe, and both are opened by synthesising the ARAM image the driver would run
  // and handing it to the ONE snapshot path (`openSpcBytes`), exactly as ff5RomMode_ /
  // snescartRomGame_ / rdRomMode_ do.
  akseq::codec::snes::NinSpcCartProbe ninspcCart_;
  // SUPER MARIO ALL-STARS' CARTRIDGE (2026-10-25 audit round): "Super Mario All-Stars is not even
  // loading or working". Its own reader (`ninspc_smas_rom`) — the SMW reader cannot claim the image
  // (measured: none of the SMW anchors exist in it), and this build had no other path to it. The
  // songs open through the SAME synthetic-snapshot route; the driver id is `smas` (the catalogue's
  // own row), whose output target is the family's Earlier writer.
  akseq::codec::snes::NinSpcSmasRomProbe ninspcSmasRom_;
  // THE QUINTET SOUND-EFFECT ROUTE'S TEMPO (docs/132 §9.5, 2026-10-25 audit round). Set for exactly one
  // `openSpcBytes` call by `openSnesSoundEffect` when the row belongs to `actraiser`/`actraiser2`, then
  // consumed and cleared by `openNinSpcSpc`: the ActRaiser driver's `$E7` is SFX-gated (a no-op in SFX
  // mode), so an effect's own `$E7 34` is not its playing rate — the bridge is given the driver's fixed
  // SFX-tick period instead. SMW effects are untouched (their engine does use the stream's tempo).
  bool snesStandaloneSfx_ = false;
  // THE TEMPO THE SOUND-EFFECT ROUTE ACTUALLY PLAYS AT, in BPM, when it overrides the stream's own tempo
  // (docs/132 §9.5): the Quintet effect engine runs on its own sync timer, not the SFX-gated `$E7`, so
  // the Song Info KPI would otherwise print the composer default (83.01 BPM for `$E7 34`) while the
  // transport played 157.04. Zero means "use the document's own tempo" (every music row and SMW's
  // translated effects). Set/consumed by `openNinSpcSpc`, read by the Song Facts fill.
  double snesSfxFixedBpm_ = 0.0;
  // THE LOADED SONG'S OWN NAME, when it has one that is not its filename: an FF5 ROM song's table
  // title, or a `.spc`'s embedded title. Empty means "use the path", which is right for a PSF or a
  // plain file import.
  std::string songDisplayTitle_;
  // THE NES SIDE OF THE SAME PICKER (docs/40): a `.nes` choice is identified by its driver's own
  // tables (`nes_rom.h`'s `probeNesRom`) and its first song is decoded through the whole import path
  // to the AKAO sequence. Kept beside `openRom` because the dialogue is one dialogue: the filter
  // offers both families and the extension decides which loader runs.
  void openNesRom(const std::filesystem::path& romPath);
  // THE SFC/SNES CARD'S THIRD ENTRY POINT: a `.spc` snapshot. FF4 and FF5 are both Super Famicom games, and
  // a `.spc` is the SPC700's own 64 KiB state plus the DSP's 128 registers, so it belongs on the same card
  // as the SFC ROM rather than on a card of its own — the card says which CONSOLE, and the extension says
  // which container.
  //
  // WHICH GAME IS DECIDED BY THE DRIVER, NOT BY THE FILENAME. `akao_snes_v1.h`'s eight-track-pointers-at-
  // `$2000` shape is FF4's; FF5's header is the zero page (docs/44 §2.4) and the two cannot be confused
  // because FF5's `$2000` is shared copied sample data rather than a header at all. So the probe decides,
  // exactly as `probeNesRom` does for the NES card, and a `.spc` whose driver is neither is refused with a
  // sentence rather than decoded into plausible garbage.
  //
  // A `.spc` is ONE SONG, not a ROM holding many, which is why this entry point takes no song index: there
  // is nothing to pick between.
  //
  // DECLARED IN THE PUBLIC CHECK SECTION ABOVE, not here: a `.spc` is reachable only through a file
  // dialog, so the headless `--spc` path needs to call it and a private member cannot be reached.

  // What the last NES ROM identified itself as, and how many songs it holds — the figures the status
  // line reports and the song picker will use.
  akseq::codec::nes::NesRomProbe nesRomProbe_{};
  // The sequence the last NES song decoded to (`driver` is Akao: it is already target-form). Empty
  // until a NES ROM is opened.
  akseq::codec::akao::Sequence nesSequence_{};
  int activeNesSongIndex_ = 0;
  bool openNesSong(int songIndex, QString* error = nullptr, bool askAboutMapping = true);
  // THE NES BANK FOR A DECODED SONG OR EFFECT (docs/124 W2). One construction, shared by `openNesSong`
  // and `openNesSoundEffect`: the source's own envelope ADSRs are copied onto every voice row (including
  // the octave copies, because a copy IS the same instrument one octave up) and the synthesized 2A03 bank
  // is built from them. Sharing it is what makes "an effect is opened like a song" true of the SOUND
  // rather than only of the code path.
  [[nodiscard]] std::shared_ptr<const akseq::play::AkaoBank> nesBankForDecodedSong(
      std::vector<akseq::codec::nes::NesBankVoiceSpec>& voiceSpecs,
      const akseq::codec::nes::NesRomSong& song) const;
  // THE NES MAPPER'S ONE CONSTRUCTION SITE: the rows from the running driver's table and the two audition
  // columns' own banks. Used by the import and by `dialogForCheck`, so a photograph or the gated preview demo
  // measures the dialog a user gets.
  InstrumentMappingDialog* nesMapperDialog();
  // The probe's own facts for the open ROM — the game title the dialog's info column leads with. Set
  // with `snesSongs_` by `openRom`, cleared with it when a folder takes over.
  akseq::codec::snes::SnesRomInfo romInfo_{};
  // THE WRAPPER RECORDS, THE IMPLEMENTATION LOADS. `openSnesSongImpl` is the family dispatch (FF5, N-SPC,
  // Suzuki, Lufia, Radical Dreamers, FF6/CT, FF4) and most of its branches return straight out of
  // `openSpcBytes`; the wrapper is what runs after ANY of them succeeds, so File > Open Recent > Songs gets
  // one entry per opened ROM song (docs/210).
  bool openSnesSong(int songIndex, QString* error = nullptr, bool replaceBankForThisImport = false);
  bool openSnesSongImpl(int songIndex, QString* error, bool replaceBankForThisImport);

  // ---- the one timeline axis, and the slot that keeps the panes on it -----------------------------
  //
  // Opaque here and defined in the .cpp's includes of `timeline_scale.h`: the shell owns exactly one,
  // hands it to every timed pane, and re-reads it whenever a pane moves it. Declared as a pointer so a
  // pane can take it before the window is shown.
  TimelineScale* timeline_ = nullptr;
  // Push the shared axis into every pane that draws it. Called when any of them zooms or scrolls, which
  // is why it is a slot and not three copies of the same four lines.
  void refreshTimelineScale();
  // Resolve the horizontal scale: the user's, or the fitted one. Requires a measurable pane.
  void resolveTimelineScale();
  // Drive the progress bar's OWN seek handler - not the signal behind it - and report where the playhead landed.
  // The distinction is the whole point: the existing test emits the signal directly and stayed green while a real
  // click did nothing, because the handler that a click reaches was never installed.
  [[nodiscard]] std::string seekWiringSelfTest();
  // Drive the arrangement's click-to-seek entry point and report where the position indicator ended up. The pane
  // had NO seek path before this, so the check is what distinguishes "wired" from "present but inert".
  [[nodiscard]] std::string timelineSeekSelfTest();
  // Click at SEVERAL x positions and check each lands where aimed. The old check clicked once, near the
  // origin, where a coordinate-space error is smallest - so it passed while a click further right drifted by
  // the width of the gutter. This sweeps the pane instead.
  [[nodiscard]] std::string seekAccuracySelfTest();
  // Seek, then read the position the way the 16ms poll reads it. A plain `seekToTick` passes an immediate check and
  // fails this one, because the render thread has not applied the request yet and `displayTick()` still reports the
  // old position - which is the "jumps to the new area but jumps back" report.
  [[nodiscard]] std::string seekHoldSelfTest();
  // Push each track's instrument name into the arrangement's rows, for the `N <instrument> <pan> [M][S]`
  // column the user asked for. Called wherever the model changes, from the same place the readouts are.
  void pushTrackInstrumentNames();
  // FF5'S OWN NAMES, ON THE BANK'S ARTICULATIONS.
  //
  // THE DEFECT THIS FIXES, reported as "when I load FF5 songs now all instruments are sine waves". The
  // naming path in `pushTrackInstrumentNames` tries three sources in order, and the LAST is
  // `instrumentModel_`, which is the FF7 CATALOGUE -- whose program 0 is literally named "Sine Wave Mid".
  // The first source is FF4's manifest, the second is `bank->articulationNames`, and the FF5 bank left that
  // vector EMPTY: `buildFf5BankForImport` pushes `articulationNames.emplace_back()` where the FF4 builder
  // pushes the row's own name. So every FF5 row fell through to the FF7 catalogue and read "Sine Wave Mid"
  // -- and auditioning it was silent, because that FF7 name has no FF5 sample behind it.
  //
  // WHY THE NAME IS ATTACHED HERE RATHER THAN IN THE BUILDER. The FF5 library is generated from
  // `sample_library.json` and carries a `contentHash` rather than a name, deliberately (a `const char*` in
  // that `constexpr` array does not compile), so the builder has no name to attach. The names live in
  // `FF5SNES/names.json`, keyed by the library JSON's 1-based `index`, and the bridge from a PROGRAM to that
  // key is the generated slot table (`kFf5SlotMap`, 0-based positions, +1 for the name files' key). That
  // table exists precisely because the join cannot be derived at run time, which is why this cannot be done
  // inside the core builder from the ROM alone.
  //
  // A COPY IS RETURNED, not a mutation: `Playback` and the panes share one `shared_ptr<const AkaoBank>`, so
  // naming it in place would need the const cast this project does not do.
  [[nodiscard]] std::shared_ptr<const akseq::play::AkaoBank> ff5BankWithNames(
      const std::shared_ptr<const akseq::play::AkaoBank>& bank) const;
  // The mixer row's controls, checked as geometry AND as values. Exists because the per-track level bar
  // was deleted with the right-hand rail and no existing check could see that a control had vanished.
  [[nodiscard]] std::vector<std::string> mixerRowSelfTest();
  // The effect rack's tabs: that Main is first and carries lanes, that every inserted effect got a tab
  // beside it, and that each of those tabs opens onto CONTENT rather than a blank page.
  [[nodiscard]] std::vector<std::string> effectRackSelfTest();
  // THE PREFERENCES PANE AGAINST THE MACHINE. Checks that the pane's device list is the SAME list
  // `akseq::audio::enumerateOutputDevices` returns — count and first label — for both WASAPI and (when
  // this build carries it) ASIO. That is what makes "the pane shows real hardware, not placeholders" a
  // measurement rather than a screenshot, and it is the one claim in this pane that a fabricated list
  // would otherwise satisfy.
  [[nodiscard]] std::vector<std::string> preferencesSelfTest();

  // -------------------------------------------------------------------------------------------
  // THE AUDIO HEALTH WARNING
  //
  // A stutter has two very different causes and the user sees only the symptom: the device never
  // opened (a driver failure), or it opened and this machine cannot feed it fast enough (dropouts at
  // too small a buffer). Both were silent before this pair; now both are said in a red status-bar
  // readout that stays while the fault does and clears itself when it does not.
  QLabel* audioAlert_ = nullptr;
  // THE ENCLOSED-SAMPLES NOTICE, the second permanent readout in the status bar and the user's own
  // request: "note on the status bar at the bottom of the application when a song is loaded saying
  // 'Loading SPC/PSF File, only using enclosed samples. For full sample library, open minipsf, ROM or
  // ISO'". It is a permanent widget for the same reason the audio warning is: a song opened from ONE
  // file keeps that property for as long as it is loaded, so a timed `showMessage` would either vanish
  // while it is still true or be overwritten by the loaded-song summary (which is itself a message).
  // It is hidden whenever the document's samples came from a full source (a ROM, a resolved psflib
  // set, an ISO) and hidden on a new/empty song.
  QLabel* enclosedSamplesNotice_ = nullptr;
  // TRUE WHEN THE LOADED DOCUMENT IS A PSF WITH NO RESOLVED `_lib` (a self-contained song, or one whose
  // library was missing and whose own enclosed data was used). Set by `openSong`; cleared by
  // `setLoadedDocument` for every non-PSF document, so a ROM/NES/new-song load cannot inherit it.
  bool psfSelfContained_ = false;
  void setEnclosedSamplesNotice(bool on);
  QTimer* audioHealthTimer_ = nullptr;
  // The counters at the previous poll, so a drop is read as a rate per second rather than a total.
  std::uint64_t lastUnderruns_ = 0;
  std::uint64_t lastOverruns_ = 0;
  bool audioStatsPrimed_ = false;
  // How many consecutive healthy polls have happened. The warning clears only after a few, so a
  // warning that flickers between two dropouts is not re-shown and cleared every second.
  int audioHealthyPolls_ = 0;
  // The last fault text shown, so the label is only restyled/rewritten when it changes.
  std::string lastAudioAlert_;
  [[nodiscard]] bool checkAudioHealth();
  void showAudioAlert(const QString& text);
  void clearAudioAlert();
  // The warning's own check: that it is wired, that its colour is the Theme's warning colour rather
  // than a literal, that showing and clearing it drives the label's visibility, and that the numbers
  // the sentence quotes are the device's negotiated ones. Reported by `--selftest-ui`.
  [[nodiscard]] std::vector<std::string> audioWarningSelfTest();

  // One complete note TIME drag, driven through the notation's own pick-and-commit path. Exists because
  // `moveNoteStart` was tested with ZERO callers: the primitive was proven and the gesture was not.
  [[nodiscard]] std::vector<std::string> noteDragSelfTest();
  [[nodiscard]] std::vector<std::string> realGroupDragSelfTest();
  [[nodiscard]] std::vector<std::string> effectTabSelfTest();
  std::string lastGroupMoveReport_;  // what the last group move actually did, for the real-gesture check
  std::size_t lastGroupMoveTargets_ = 0;  // how many selected notes the last group move actually targeted
  // THE PIANO-KEY AUDITION: that the key click is CONNECTED in this window, and that a click actually starts
  // a note through the Playback. The user's item 3, and the kind of claim that passes every other check while
  // the feature does nothing — so it is driven through the pane's own click entry point and read back from
  // the Playback's audition count rather than asserted from the mechanism.
  [[nodiscard]] std::vector<std::string> auditionSelfTest();
  // THE PROGRAM IN FORCE AT THE PLAYHEAD on a track: the last `0xA1` ProgramChange at or before
  // `playheadTick_`, falling back to the Player's own live program when the scan finds none. A track changes
  // instrument mid-song (0xA1 fires 1635 times across the FF7 set), so what a key click must sound like is
  // the instrument AT THE PLAYHEAD, not the track's declared one.
  [[nodiscard]] int programAtPlayhead(std::size_t track) const;
  // Apply a region's new repeat count to the model, through the undo stack. The view asks; the shell
  // writes, which is the same split every other edit in this window uses.
  void onRegionRepeatRequested(std::size_t track, std::int32_t modelStartTick,
                               std::int32_t modelEndTick, int nextCount);
  // A region dragged to a new start. The write goes through `edit::moveLoopRegion`, which reports the
  // distance it could actually make — the format can only express table deltas, so "requested" and
  // "achieved" are different numbers and the status line says both rather than implying the pointer won.
  void onRegionMoveRequested(std::size_t track, std::int32_t modelStartTick,
                             std::int32_t modelEndTick, std::int32_t newStartTick);
  // Which effects the selected track has INSERTED, from `effectRack().inUse`, pushed into the rack as tabs.
  // The rack never guesses: `on` (still in force at the end of the track) is a different question from
  // `inUse` (the track touches it at all), and only the second one creates a tab.
  void refreshEffectRack();
  // Keep the overlay exactly covering the splitter, and keep it above its children. Called whenever the
  // splitter is resized, because an overlay that lags the widget under it stops being one bar.
  void layoutPlayheadOverlay();
  // How many times the model has been pushed into the views. Reported so "the view never got the
  // sequence" can be told apart from "the refresh never ran" without a print that buffering can hide.
  int refreshFromModelCalls_ = 0;
  // The unrolled music timeline, owned by the Player and copied out on load so the views can draw the
  // axis the audio plays on. Empty while no song is open.
  akseq::play::ExpandedTimeline musicTimeline_;
  // THE SONG AS PLAYED, as a `Sequence`, for the panes that draw notes.
  //
  // The notation drew the model, where a counted loop appears once, against an axis whose length counts every
  // pass - so past the first repeat the notes and the bar lines disagreed. This holds the unrolled form in the
  // shape the layout code already takes, so the picture and the audio come from one walk.
  //
  // Built in `refreshExpandedForViews` and owned here because the panes hold a POINTER to a sequence.
  akseq::codec::akao::Sequence expandedSeq_;
  bool hasExpandedSeq_ = false;
  void refreshExpandedForViews();
  bool hasMusicTimeline_ = false;
  QFileSystemWatcher* themeWatcher_ = nullptr;
};

}  // namespace akseq::ui
