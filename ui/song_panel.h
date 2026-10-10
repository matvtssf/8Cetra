// SongPanel — the Song tab: what the loaded song IS, and the hardware budget it has to live in
// (docs/15-qt-port-inventory.md §1.12.4; docs/17-qt-migration-plan.md Q7).
//
// THE TAB IS A READOUT, AND A COMPACT ONE. The overhaul that produced this shape removed from it the
// three things that were never its job: the Open/New buttons (the ribbon owns them), the file list
// (moved into the SongListDialog modal, which opens when a song source is loaded), and the paragraphs
// of explanation the Win32 shell's detail panel carried — the channel-limit sentences, the SPU note,
// the fit/over prose. What is left is four short sections: what the song is called and where it came
// from, which driver it runs on, the hardware numbers it must live inside, and how long it is. The
// tab is also HIDDEN when no song is loaded, like every other tab — with nothing to describe, the
// empty body moved to the shell's own empty-state page.
//
// THE PANEL IS A READER, AND THAT IS THE DESIGN. `setFacts` is the only way in, and there is no way out
// except two signals — pick another driver, change the reverb preset. It opens no files, holds no song
// and keeps no state beyond the facts it was handed, which is what lets a headless check build one, hand
// it facts and ask `summary()` what it is showing with no window on screen.
//
// COLOUR AND TEXT. Every colour comes from Theme (docs/16 §16.6) and every user-visible word from
// `akseq::loc::tr`. The few palette roles this pane names are at the top of `song_panel.cpp`.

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
  // THE SONG'S REVERB PRESET — one field in the sequence HEADER (`Sequence::reverbType`), not a track property.
  // `reverbType` is the header's value (1..6 select a preset; 0 and anything past the table mean no reverb).
  // `reverbDerived` is true for an FF4 import, where the converter chose the preset from the S-DSP echo delay
  // rather than the song carrying one.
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

 signals:
  // THE TWO EDITS THIS PANE CAN ASK FOR, raised as signals for the same reason every other edit here is:
  // the panel holds facts and cannot reach the song, so the shell owns the write. The driver is a session
  // property and the reverb preset is a song-wide header field, which is why both live here rather than on
  // a track's effect lane.
  void driverChangeRequested(const QString& driverId);
  void reverbRequested();

 private:
  // THE TWO PAINTED CONTROLS THIS PANE NEEDS AND QT DOES NOT PROVIDE. Each carries a colour pair the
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
  // created with. The captions remember their catalog key as a `locKey` property (set in `markLabel`), and
  // `refresh()` re-resolves the sentences that depend on the song's facts.
  void retranslate();

 private:
  Theme theme_ = Theme::dark();
  SongFacts facts_;

  QFrame* detail_ = nullptr;
  QWidget* body_ = nullptr;

  QLineEdit* title_ = nullptr;
  QLineEdit* fileName_ = nullptr;

  QLabel* version_ = nullptr;
  DriverDropDown* driverDown_ = nullptr;
  DriverMenu* menu_ = nullptr;

  QLabel* tracks_ = nullptr;
  QLabel* channels_ = nullptr;
  QLabel* aram_ = nullptr;
  AramMeter* meter_ = nullptr;
  QLabel* reverb_ = nullptr;
  QPushButton* reverbButton_ = nullptr;

  QLabel* length_ = nullptr;
  QLabel* bpm_ = nullptr;
  QLabel* loop_ = nullptr;
};

}  // namespace akseq::ui
