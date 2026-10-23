// ReverbDialog — the song's reverb preset, and the numbers that make it choosable.
//
// WHY THIS EXISTS. `Sequence::reverbType` is one halfword in the sequence header and nothing in the app read it
// or wrote it: a song played through whichever preset its header named, and a user had no way to see which one
// that was or to try another. For an FF4 import that is worse than it sounds, because the preset there is not
// authored at all - the converter DERIVES it from the S-DSP echo delay by nearest extent, so the preset a user
// hears is the output of a nearest-neighbour search they cannot inspect.
//
// WHAT IT SHOWS, AND WHY THOSE FOUR COLUMNS. The PSX reverb is one hardware network; the seven presets are
// register sets the driver carries, and the only continuous control AKAO offers is 0xEA's wet depth. So
// "best sounding" is a choice between fixed characters, and the columns are the facts that decide it:
//
//   preset      the driver's own name, with its type number (the value the header stores)
//   first tap   the shortest delay path, which is what the ear hears as the onset of the effect
//   extent      the longest path - the tail, and the number the FF4 converter matches on
//   buffer      the SPU RAM the delay line occupies, which is the one part of the ARAM budget that moves
//               when this choice changes
//
// UNITS. The delays come from `codec::snes::psxPresets()`, which derives them from the preset table's own
// address fields - NOT from a second copy typed here, so the dialog cannot disagree with the converter about
// what a preset is. That function also carries the ms-per-unit factor, which was corrected from 4 halfwords per
// reverb step to 2; every extent in this table was double its real length before that.
//
// SCOPE, SAID IN THE DIALOG. The preset is a property of the SONG's header, not of a track, so this is reached
// from the Songs tab rather than from a track's effect lane - a lane is a time series and this is one value.
#pragma once

#include "theme.h"

#include <QDialog>
#include <QString>

#include <vector>

class QTableWidget;

namespace akseq::ui {

class ReverbDialog : public QDialog {
  Q_OBJECT

 public:
  // `currentType` is `Sequence::reverbType` as loaded (1..6 select a preset; 0 and anything past the table mean
  // no reverb at all). `derivedFromFf4Echo` says the preset was chosen by the FF4 converter rather than carried
  // by the song, and `ff4EchoDelayMs` is the delay it was chosen from - both are needed for the provenance line
  // and neither can be recovered from the type alone.
  // `effectName` is the word for this effect in the RUNNING driver's hardware: "Reverb" on a PlayStation
  // target, "Echo" on a Super Famicom one (the user's rule, 2026-10-19). Passed in rather than resolved
  // here, because the dialog does not know the session's driver and two derivations could disagree.
  // `sourceDriverId` is the song's SOURCE ("ffx" for a Square PS2 import). When it is "ffx" the dialog
  // adds a note naming the driver's own SPU2 reverb (two independent units, 2 MB delay RAM, measured
  // area addresses on 109 Battle) so the user can see what the real hardware uses next to the PS1
  // presets this build currently plays. Empty = no note.
  ReverbDialog(const Theme& theme, const QString& effectName, int currentType, bool derivedFromFf4Echo,
               double ff4EchoDelayMs, const QString& sourceDriverId = QString(),
               QWidget* parent = nullptr);

  // The type the user has selected: the preset the caller should write into the header.
  [[nodiscard]] int chosenType() const;
  // One line for `--report` and the headless check: what this dialog would set, and what it was.
  [[nodiscard]] QString summary() const;
  // SELECT a row without a mouse, so a check can walk the table rather than only photograph it. Out-of-range
  // indexes are ignored rather than clamped, because a caller asking for a row that is not there has a bug.
  void selectRowForCheck(int row);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  Theme theme_;
  QTableWidget* table_ = nullptr;
  // The `reverbType` each row stands for, in row order. Read back by `chosenType` rather than recomputing the
  // preset list, so a row and the type it applies cannot drift apart.
  std::vector<unsigned> types_;
  int currentType_ = 1;
};

}  // namespace akseq::ui
