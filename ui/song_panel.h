// SongPanel — the Song tab: what the loaded song IS, and the hardware budget it has to live in
// (docs/15-qt-port-inventory.md §1.12.4, 27 elements; docs/17-qt-migration-plan.md Q7).
//
// WHY THIS PANE EXISTS, in the user's own terms. The tab labelled "Songs" has to answer five questions
// before anything else in the app can: which song is open, where it came from, which music system
// (driver) it is written for, how many tracks and hardware channels it needs against what the driver
// has, and how much of the SPU's 512 KiB of sample RAM its bank occupies. The Win32 shell drew exactly
// that here (`app/main.cpp:5265-5655`); the Qt shell put the arrangement editor on this tab instead, so
// the tab named after the song said nothing about it at all.
//
// THE PANEL IS A READER, AND THAT IS THE DESIGN. `setFacts` is the only way in, and there is no way out
// except three signals — choose a folder, start a new song, choose another driver. It opens no files,
// holds no song and keeps no state beyond the facts it was handed, which is what lets a headless check
// build one, hand it facts and ask `summary()` what it is showing with no window on screen.
//
// COLOUR AND TEXT. Every colour comes from Theme (docs/16 §16.6) and every user-visible word from
// `akseq::loc::tr`. The inventory's RGB values were mapped by ROLE onto theme.h's tokens; the few roles
// the palette has no token for are named in one place at the top of `song_panel.cpp` and reported to
// the Lead rather than re-invented as literals here. The Win32 original's hardcoded units and brackets
// ("KiB", the brackets around the bank name, "(est.)") are deliberately NOT copied — inventory §F #4
// calls them out as the defect they are.

#pragma once

#include "theme.h"

#include <QString>
#include <QWidget>

class QListWidget;

#include <cstdint>

class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;

namespace akseq::ui {

// Everything the Song tab shows, as plain facts. A struct of values rather than a pointer to the
// shell's own state: the panel cannot read the loaded song, so it cannot disagree with the shell about
// what the song is — it can only say what it was told, and `summary()` says exactly that.
struct SongFacts {
  bool loaded = false;
  QString title;          // the song's title, as shown
  QString fileName;       // the source file's name
  QString bankName;       // e.g. "FF7 sample bank", or empty
  QString bankSource;     // where the bank came from
  QString driverId;       // "ff7" etc.
  int trackCount = 0;     // the sequence's track count
  int noteCount = 0;
  int channelsUsed = 0;   // distinct hardware channels the song's tracks land on
  int channelsBudget = 0; // the driver's channel budget
  long long aramUsedBytes = 0;
  long long aramTotalBytes = 0;
  long long aramBankBytes = 0;
  long long aramDriverBytes = 0;   // an estimate
  long long aramOpcodesBytes = 0;
  // THE ECHO/REVERB DELAY LINE, which is the one part of ARAM that grows with a SETTING rather than with the
  // song. `chip::spu::reverbBufferBytes(preset)` derives it from the preset's own delay fields, so raising a
  // delay raises this. Zero today because reverb is not implemented — and reported as zero rather than
  // omitted, because a budget line that silently disappears reads as "this costs nothing".
  long long aramEchoBytes = 0;
  // THE SONG'S REVERB PRESET — one field in the sequence HEADER (`Sequence::reverbType`), not a track property,
  // and the only ARAM line that is a SETTING rather than a measurement: the preset's delay line is what the
  // "echo" share of the budget is made of, so changing it moves the budget. `reverbType` is the header's value
  // (1..6 select a preset; 0 and anything past the table mean no reverb). `reverbDerived` is true for an FF4
  // import, where the converter chose the preset from the S-DSP echo delay rather than the song carrying one,
  // and `reverbDerivedDelayMs` is the delay it chose from — shown in the dialog so a derived value is not
  // presented as an authored one.
  int reverbType = 0;
  bool reverbDerived = false;
  double reverbDerivedDelayMs = 80.0;
  int maxTracks = 0;               // the driver's limit
  double lengthSeconds = 0.0;
  double bpm = 0.0;
  bool hasLoop = false;
  std::int32_t loopStart = 0;
  std::int32_t loopEnd = 0;
  bool dirty = false;              // unsaved edits
};

class SongPanel : public QWidget {
  Q_OBJECT

 public:
  explicit SongPanel(const Theme& theme, QWidget* parent = nullptr);
  void setTheme(const Theme& theme);
  void setFacts(const SongFacts& facts);
  // One line, for `--report` and for the headless check: what this panel is showing. `summary()` is a
  // DIAGNOSTIC, not UI text — it is English field names and numbers, the same choice
  // `InstrumentPanel::summary()` made.
  [[nodiscard]] QString summary() const;
  // THE SONG LIST BELONGS HERE, IN THE SONG TAB, not in a column that is visible on every tab.
  //
  // The shell used to own a fixed-width left column holding this list. That is the Win32 shell's sidebar, and
  // it meant the list occupied body width on the Sequencer, Instruments, MML and Samples tabs too — 210px of
  // a portable window spent on something only this tab uses. The list is part of what the Songs tab IS, so
  // the tab owns it and the column is gone.
  //
  // The WIDGET is exposed rather than wrapped in accessors: the shell fills it from the song folder and
  // reacts to the selection, which is a list of files and nothing to do with the panel's own facts.
  [[nodiscard]] QListWidget* songList() const { return songList_; }

 signals:
  // The two buttons the Win32 shell drew in this tab's own column (elements 1 and 2). The panel does
  // not open a dialog or touch the filesystem: that is the shell's business, and a panel that did it
  // could not be tested without one.
  void folderRequested();
  void newSongRequested();  // The user clicked the driver drop-down, the menu opened over the panel, and one was picked — or the
  // same one again, in which case the shell is free to say "already on this driver" rather than the
  // panel silently swallowing the choice.
  void driverChangeRequested(const QString& driverId);
  // THE REVERB PRESET. A signal rather than a dialog here, for the same reason `folderRequested` is: the panel
  // holds facts and cannot reach the song, so the shell owns the edit. The preset is song-wide (a header field),
  // which is why this button lives in this pane rather than on a track's effect lane.
  void reverbRequested();

 private:
  // THE THREE PAINTED CONTROLS THIS PANE NEEDS AND QT DOES NOT PROVIDE. Each carries a colour pair the
  // palette owns per-element — the meter's over/under fill, the drop-down's value colour, the menu's
  // per-row colour — so each is drawn from Theme rather than styled from it. They are defined in
  // `song_panel.cpp`: they are this panel's own hands and nothing else in the app may use them.
  class AramMeter;
  class DriverDropDown;
  class DriverMenu;

  void build();
  void applyStyle();
  void refresh();
  void openDriverMenu();

 public:
  // RE-WORD THE WHOLE PANE, which is what a language change does not otherwise reach (docs/21). Every caption
  // here is built ONCE in `build()`, so a runtime switch left the Songs tab in the language the window was
  // created with — "Open…", "New Song…" and "no song is loaded" beside translated menus. The captions remember
  // their catalog key as a `locKey` property (set in `markLabel`), and `refresh()` re-resolves the sentences
  // that depend on the song's facts.
  void retranslate();

 private:
  Theme theme_ = Theme::dark();
  SongFacts facts_;

  QPushButton* folder_ = nullptr;
  QPushButton* newSong_ = nullptr;
  // The song list, owned by this tab (see `songList()`).
  QListWidget* songList_ = nullptr;
  QFrame* detail_ = nullptr;
  QWidget* body_ = nullptr;
  QLabel* nothing_ = nullptr;

  QLineEdit* title_ = nullptr;
  QLineEdit* fileName_ = nullptr;
  QLabel* bank_ = nullptr;

  QLabel* version_ = nullptr;
  QLabel* alloc_ = nullptr;
  QLabel* priority_ = nullptr;
  QPushButton* change_ = nullptr;
  DriverDropDown* driverDown_ = nullptr;
  DriverMenu* menu_ = nullptr;

  QLabel* tracks_ = nullptr;
  QLabel* channels_ = nullptr;
  QLabel* aram_ = nullptr;
  AramMeter* meter_ = nullptr;
  QLabel* breakdown_ = nullptr;
  QLabel* note_ = nullptr;
  // The song's reverb preset and the button that changes it. The value label is a readout like the others;
  // the button is the one control in the memory section, because this is the one figure made of a SETTING.
  QLabel* reverb_ = nullptr;
  QPushButton* reverbButton_ = nullptr;
  QLabel* limitChannels_ = nullptr;
  QLabel* limitAram_ = nullptr;

  QLabel* length_ = nullptr;
  QLabel* bpm_ = nullptr;
  QLabel* loop_ = nullptr;
  QLabel* state_ = nullptr;
};

}  // namespace akseq::ui
