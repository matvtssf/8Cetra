// SongPanel — the Song tab: modern web-inspired dashboard readout for loaded song facts
// and audio hardware budget.
//
// THE TAB IS A MODERN DASHBOARD READOUT. Refactored from the old Win32 property form into a
// web-inspired layout: a prominent hero card with song identity and sound engine badges, a top row of
// KPI metric cards (runtime length, tempo, active tracks, sequence note events), and a two-column grid
// detailing the SPU sample memory (ARAM) budget with breakdown, the music system driver architecture,
// hardware DSP reverb configuration, and playback loop structure.
//
// Every colour comes from Theme (docs/16 §16.6) and every user-visible word from `akseq::loc::tr`.

#pragma once

#include "theme.h"
#include "akseq/codec/akao/akao_seq.h"

#include <QString>
#include <QWidget>

#include <cstdint>

class QComboBox;
class QFrame;
class QLabel;
class QPushButton;
class QScrollArea;

namespace akseq::ui {

// Everything the Song tab shows, as plain facts.
struct SongFacts {
  bool loaded = false;
  QString title;          // the song's title, as shown
  QString fileName;       // the source file's name
  QString bankName;       // e.g. "FF7 sample bank", or empty
  QString bankSource;     // where the bank came from
  QString driverId;       // "ff7" etc. — WHERE THE SONG CAME FROM (an FF4 import is stamped "ff4")
  // THE DRIVER THE SEQUENCER IS IN, which is a different fact from `driverId` above. A ROM import's
  // provenance id names hardware this build does not run, so showing it as the driver in force read as
  // "DRIVER MODE: FINAL FANTASY IV / FUTURE" on a song playing through the PlayStation driver. The pane's
  // driver row shows THIS one, and its Change button opens the modal that sets it.
  QString currentDriverId;
  int trackCount = 0;     // the sequence's track count
  int noteCount = 0;
  int channelsUsed = 0;   // distinct hardware channels the song's tracks land on
  int channelsBudget = 0; // the driver's channel budget
  long long aramUsedBytes = 0;
  long long aramTotalBytes = 0;
  // THE LOADED SONG'S OWN SAMPLES — the first cell of the breakdown, and the term the user's rule is about:
  // "the amount of RAM used for the samples used in that song only", resolved live through the driver's own
  // program map rather than read off the imported library.
  long long aramSamplesBytes = 0;
  // THE WHOLE LOADED BANK'S SAMPLE BYTES, beside it and labelled apart: for an FF5/FF6 import this is the
  // game's imported library, and for a PSF song it equals `aramSamplesBytes` (FF7 loads its whole bank per
  // song). It is never the figure the meter points at.
  long long aramLibraryBytes = 0;
  long long aramDriverBytes = 0;   // an estimate
  long long aramOpcodesBytes = 0;
  long long aramEchoBytes = 0;
  // WHAT THE SAMPLE FIGURE IS MADE OF, so the card can say which quantity it is: the distinct articulations the
  // song's programs select, the bank's own count, and how many programs select no sample at all (percussion and
  // noise voices) — counted and named rather than charged for.
  int aramSongArticulations = 0;
  int aramBankArticulations = 0;
  int aramUnmappedPrograms = 0;
  // THE DRIVER WHOSE MAXIMUM `aramTotalBytes` IS, by its own title ("FINAL FANTASY VII"), filled from the same
  // driver `aramFigures` took the limit from so the name and the number cannot describe two machines.
  QString aramBudgetOwner;
  // THE CHIP THAT LIMIT BELONGS TO, from the registry's own `driverChipLabel` ("PSX" / "SNES/SFC"). The card's
  // title names it, so a 64 KiB budget is visibly the S-DSP's rather than a PlayStation figure that shrank.
  QString aramChipLabel;
  // THE PLAYBACK UNIT (docs/189 D189-5/D189-6, 2026-11-13): the engine the selected output driver declares,
  // the engine ACTUALLY sounding the session in this build (the PS1 SPU fallback while a target's renderer is
  // unbuilt), and whether that fallback is in force. The memory card's title and its owner are filled from
  // these, so the pane cannot present the PS1 SPU's 512 KiB as another machine's own budget (docs/188 M4).
  QString playbackEngine;
  QString playbackDeclaredEngine;
  bool playbackFallback = false;
  int reverbType = 0;
  bool reverbDerived = false;
  double reverbDerivedDelayMs = 80.0;
  // THE N64 SESSION'S OWN REVERB (docs/171 §171.3, filled with the engine's real table numbers per the
  // user's 2026-11-12 report: "it says reverb delay line - and delay line buffer size - (not very
  // informative)"). The Player runs a cleanroom simulation of the source engine's AL aux bus (SM64's 17
  // session presets / Zelda64's sReverbSettings), not the PS1 SPU preset; these strings carry that unit's
  // preset name, its delay line, its ring-buffer size and the algorithm facts (feedback/leak/low-pass) plus
  // what the SONG's own stream carries (per-channel reverb sends). Empty for every non-N64 session, so no
  // other row changes.
  QString n64ReverbText;
  QString n64ReverbDelayText;
  QString n64ReverbBufferText;
  QString n64ReverbModeText;
  // THE DECOMPILED TABLE the numbers came from (play::N64ReverbPreset::citation), shown as the preset
  // control's tooltip: the user asked WHERE the reverb data comes from, and a tooltip that names
  // `sReverbSettings[N]` in the game's session_config.c answers it without cluttering the card.
  QString n64ReverbCitation;
  // THE S-NES S-DSP ECHO STATE (docs/132 §2.6a), carried straight off the loaded document. The PS1 reverb is
  // one preset index (`reverbType` above); the Super Famicom echo is a different unit with its own EDL/EFB/
  // EVOL/EON/FIR registers. `present == false` for every PlayStation source, so nothing in the PS1 rows
  // changes; when it IS present the pane shows these registers INSTEAD of a PS1 preset, because a preset
  // number would name a machine that is not making the sound.
  akseq::codec::akao::SnesEchoState snesEcho;
  int maxTracks = 0;               // the driver's limit
  // THE RUNNING DRIVER'S CHANNEL MODEL (config/driver.h `driverChannelsAreSoftware`): true for the N64/IT
  // software mixers, whose channel budget is software voices over a stereo pair. Words the Tracks tile's
  // subtitle and the Playback card's polyphony row (user, 2026-11-12: the N64 pane said "Hardware channels
  // allocated" and "Hardware Polyphony" while showing a software-channel budget).
  bool softwareChannels = false;
  double lengthSeconds = 0.0;
  double bpm = 0.0;
  bool hasLoop = false;
  std::int32_t loopStart = 0;
  std::int32_t loopEnd = 0;
  bool dirty = false;              // unsaved edits
  // MUSIC THIS FILE DOES NOT CONTAIN, in one sentence, or empty.
  //
  // A source can hold music whose PLAYBACK the sequence alone cannot decide -- FF6's `$FC
  // CpuControlledJump` jumps only if a bit the GAME CPU writes is set, and `Dancing Mad` gates a first
  // region and then a second -- so a track that stops at such a gate is TRUNCATED, not complete. This
  // carries that fact to the pane the user looks at; before it existed the information lived in
  // `Sequence::diagnostics`, which nothing user-visible read, and the truncation was invisible in the
  // running app.
  QString importNote;
  // THE CENTRAL FORMAT, VISIBLE (docs/189 item A/B): the session's hub projection for this song - the document the
  // migration is converging on. `hubRefused` means the family has no adapter yet and is refused by NAME; `hubDetail`
  // is the English diagnostic report (hub projection + the selected output driver's ledger) on the tooltip.
  bool hubProjected = false;
  bool hubRefused = false;
  int hubTracks = 0;
  int hubNotes = 0;
  int hubGaps = 0;  // named approximations / not-realized facts the hub realization reports
  QString hubDetail;
};

class SongPanel : public QWidget {
  Q_OBJECT

 public:
  explicit SongPanel(const Theme& theme, QWidget* parent = nullptr);
  void setTheme(const Theme& theme);
  void setFacts(const SongFacts& facts);
  // THE SONG-LEVEL EFFECT'S NAME, from the RUNNING driver's hardware: "Reverb" on a PlayStation target,
  // "Echo" on a Super Famicom one (the user's rule, 2026-10-19). `superFamicom` also decides the processing
  // row's own sentence, because the S-DSP and the PS1 SPU are different units, not two words for one.
  void setEffectName(const QString& name, bool superFamicom);
  void retranslate();
  // THE CARD'S OWN READBACK, for the headless check: the four labels that carry the hardware's word, as
  // rendered. A screenshot of the Songs tab can miss the right-hand card entirely (the pane scrolls and the
  // card sits below the fold at this window size), so "the card says Reverb on a PS1 target" has to be
  // readable from stdout as well as by eye.
  [[nodiscard]] QString effectCardReport() const;
  [[nodiscard]] QString summary() const;
  // The per-song GC AUX effect row reads QSettings; the shell calls this after cycling the choice (refresh itself
  // stays private because every other caller fills facts first).
  void refreshGcAuxEffect() { refresh(); }

 signals:
  // THE PANE ASKS; THE SHELL OPENS THE MODAL. No id travels with this: the choice belongs to a modal the
  // shell owns (driver_change_dialog.h), and the panel would otherwise have to know the registry's id
  // space, decide what is selectable, and apply the result - three jobs it does not do anywhere else.
  void driverChangeRequested();
  void reverbRequested();

 private:
  class AramMeter;

  void build();
  void applyStyle();
  void refresh();
  // Re-word the two rows whose WORD depends on the running driver's channel model (the Tracks tile's
  // subtitle and the Playback card's polyphony row): called at the end of `refresh`, after every other row is
  // filled, so a software mixer says "Software channels" where a console row says "Hardware channels".
  void applyChannelModelWords();
  // Re-word the four labels that carry the song-level effect's name (card title, preset row, delay-line row,
  // processing-mode row) and the preset button's tooltip. Separate from `setEffectName` because `retranslate`
  // must re-apply them after the locale-keyed labels are re-resolved.
  void applyEffectNameLabels();
  // The S-DSP echo rows: their values, and which machine's rows (PS1 preset vs S-DSP echo) are visible.
  // One place, so the two hardware effects can never be shown beside each other.
  void applyEchoRows();
  // The "Current Driver System" row's value and the Change button's word. Separate from `refresh()` because
  // `refresh()` has an unloaded branch that returns early, and the driver is a SESSION fact that exists
  // whether or not a song is open.
  void updateCurrentDriverRow();

  Theme theme_ = Theme::dark();
  SongFacts facts_;

  QScrollArea* scrollArea_ = nullptr;
  QWidget* contentWidget_ = nullptr;

  // Hero Card
  QFrame* heroCard_ = nullptr;
  QLabel* heroTitle_ = nullptr;
  QLabel* heroFileName_ = nullptr;
  QLabel* heroBankName_ = nullptr;
  QLabel* heroVersionBadge_ = nullptr;
  QLabel* heroSystemBadge_ = nullptr;
  QLabel* heroStatusBadge_ = nullptr;

  // KPI Metric Tiles
  QLabel* kpiLengthValue_ = nullptr;
  QLabel* kpiLengthUnit_ = nullptr;
  QLabel* kpiTempoValue_ = nullptr;
  QLabel* kpiTempoUnit_ = nullptr;
  QLabel* kpiTracksValue_ = nullptr;
  // THE TRACKS TILE'S SUBTITLE AND THE PLAYBACK CARD'S POLYPHONY ROW ARE WORDED FROM THE DRIVER'S CHANNEL
  // MODEL (`SongFacts::softwareChannels`): a software mixer shows "Software channels allocated" / "Software
  // Polyphony", the console rows keep the hardware words. Stored so `applyChannelModelWords` (run from
  // refresh() and again from retranslate() after its catalog walk) can re-word them without a second
  // catalogue key map.
  QLabel* kpiTracksSub_ = nullptr;
  QLabel* polyphonyRowLabel_ = nullptr;
  QLabel* kpiNotesValue_ = nullptr;

  // Sound Engine Driver Card
  QFrame* driverCard_ = nullptr;
  // THE ROW THAT REPLACED THE TARGET-DRIVER DROPDOWN: a readout of the driver in force plus the button
  // that changes it. The dropdown and its pop-up menu are gone (see the .cpp for why).
  QLabel* driverCurrentValue_ = nullptr;
  QPushButton* driverChangeButton_ = nullptr;
  QLabel* driverArchBadge_ = nullptr;
  QLabel* driverAkaoVer_ = nullptr;
  // THE "IMPORT NOTE" ROW: the value label and its row, both hidden when `SongFacts::importNote` is empty.
  // The ROW is kept as well as the label because hiding only the label leaves a row's height behind, which
  // reads as a blank field rather than as "nothing to report".
  QLabel* importNote_ = nullptr;
  QWidget* importNoteRow_ = nullptr;
  // THE CENTRAL FORMAT ROW (docs/189 A/B): the song's hub projection, or the NAMED refusal for a family without an
  // adapter. Hidden when the session has no hub at all, so an unprojected session is unchanged.
  QLabel* hub_ = nullptr;
  QWidget* hubRow_ = nullptr;

  // SPU Sample Memory (ARAM) Card
  QFrame* aramCard_ = nullptr;
  // The card's title, re-worded from the budget's own chip so a Super Famicom target's 64 KiB card says
  // S-DSP rather than SPU (the PlayStation's part). The source is the same `driverChipLabel` the ARAM row
  // names, carried on SongFacts — never a second rule about which machine a total implies.
  QLabel* aramCardTitle_ = nullptr;
  QLabel* aramStatusBadge_ = nullptr;
  QLabel* aramBudgetVal_ = nullptr;
  // The driver whose budget `aramBudgetVal_` is, in the row beside it — a dim parenthetical, so the 512 KiB
  // total is attributable to the output driver making the sound.
  QLabel* aramBudgetOwnerVal_ = nullptr;
  AramMeter* meter_ = nullptr;
  QLabel* aramBankVal_ = nullptr;
  QLabel* aramOpcodesVal_ = nullptr;
  QLabel* aramDriverVal_ = nullptr;
  QLabel* aramEchoVal_ = nullptr;
  // (There was an `aramSourceVal_` label here, holding a hardcoded English paragraph under the ARAM cells.
  // The user asked for it to be removed on 2026-10-14: "That needs to be removed, it's too sloppy, too much
  // info and is not needed". Nothing took its place — the four cells and the budget badge carry the facts.)

  // DSP Reverb & Echo Card
  QFrame* reverbCard_ = nullptr;
  // The word the card uses for the effect, and the three labels that carry it (title, preset row, delay-line
  // row, processing-mode row). Kept as pointers because the name changes with the SESSION's driver while the
  // panel lives on, and `retranslate()` re-words the locale-keyed ones — which would otherwise restore the
  // format's word over the hardware's.
  QString effectName_ = QStringLiteral("Reverb");
  bool effectIsSnes_ = false;
  QLabel* reverbCardTitle_ = nullptr;
  QLabel* reverbPresetLabel_ = nullptr;
  QLabel* reverbDelayLabel_ = nullptr;
  QLabel* reverbModeLabel_ = nullptr;
  QPushButton* reverbButton_ = nullptr;
  QLabel* reverbDelayVal_ = nullptr;
  QLabel* reverbBufferVal_ = nullptr;
  // THE S-DSP ECHO DETAILS (2026-10-25 audit: "put the details in the Song Info menu as well"). One row per
  // register the echo is configured by, plus where the state was read from. They are shown only when the
  // loaded song carries a present `Sequence::snesEcho`; the two PS1-only rows (preset button, echo buffer
  // size) are hidden then, so the card never mixes the two machines.
  QWidget* reverbPresetRow_ = nullptr;
  QWidget* reverbBufferRow_ = nullptr;
  QWidget* echoEnabledRow_ = nullptr;
  QLabel* echoEnabledVal_ = nullptr;
  QWidget* echoDelayRow_ = nullptr;
  QLabel* echoDelayVal_ = nullptr;
  QWidget* echoFeedbackRow_ = nullptr;
  QLabel* echoFeedbackVal_ = nullptr;
  QWidget* echoVolumeRow_ = nullptr;
  QLabel* echoVolumeVal_ = nullptr;
  QWidget* echoRoutingRow_ = nullptr;
  QLabel* echoRoutingVal_ = nullptr;
  QWidget* echoFirRow_ = nullptr;
  QLabel* echoFirVal_ = nullptr;
  QWidget* echoSourceRow_ = nullptr;
  QLabel* echoSourceVal_ = nullptr;

  // Playback & Loop Structure Card
  QFrame* loopCard_ = nullptr;
  QLabel* loopBadge_ = nullptr;
  QLabel* loopRangeVal_ = nullptr;
  QLabel* polyphonyVal_ = nullptr;
  QLabel* docStateVal_ = nullptr;
};

}  // namespace akseq::ui
