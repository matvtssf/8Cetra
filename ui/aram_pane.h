// AramPane — the audio RAM budget, as a bar (docs/17 §17.9.45).
//
// WHAT IT SHOWS. How much of the music system's sample RAM is occupied, against THE CURRENT OUTPUT DRIVER'S
// MAXIMUM. The limit is not a constant here — "if it's an SNES/SFC, 64K is the limit. If it's PSF, it's 512K" —
// and both are already facts in the driver registry (`budget.aramBytes`: 512 KiB for ff7/ff8/ff9, 64 KiB for the
// Super Famicom line), so this reads them rather than carrying a second copy that could drift.
//
// THE MAXIMUM IS THE DRIVER PLAYING THE SONG, NOT THE MACHINE THE MUSIC CAME FROM. The user's rule, 2026-10-13:
// *"The purpose of the ARAM output is to show the maximum of the current driver. Because FF7 is the only current
// OUTPUT driver, 512K must be used. In the future when we have SNES output drivers, THEN we will use 64K."* So
// every import today — FF4, FF5, FF6, NES — reads 512K, and this pane shows 64K the day a Super Famicom driver
// becomes the current output driver. A round of this work took the source driver's budget instead; it was wrong
// and it was reverted, and `shell.h`'s `AramFigures` carries the same rule where the figures are declared.
//
// WHAT IT COUNTS is the whole sample library the session has resident, not the opened song's own bytes — the
// user's report, verbatim: *"The ARAM target at the top right of the UI is not for the entire sample library, it
// is only to show the estimated RAM usage of the currently loaded SONG."* That was about SCOPE, and it was a real
// defect: the bank figure is now the whole game library (every articulation resident in it), the Songs tab copies
// these same figures instead of deriving its own, and the chip name comes from the driver the limit came from.
//
// WHAT IT COUNTS, in parts. Used bytes, not the file's size:
//
//   * the sample bank's own bytes — the real quantity, measured from the parsed bank;
//   * the sequence's opcodes (`Sequence::size`), which is why "if the musical sequence gets large, it should
//     affect the used memory" holds: a longer song is literally more bytes here;
//   * the driver's estimated footprint;
//   * the echo/reverb delay line, when one exists.
//
// THE DRIVER RUNTIME ROW IS THE ONE THAT IS AN ESTIMATE. It is zero until something measures it: an estimated
// member of the sum rather than a number invented to make the breakdown look complete, and the pane says so
// in the row's tooltip. Every other part is measured.
//
// THE ECHO ROW IS THE ONE THAT WILL MOVE WITH A SETTING. `chip::spu::reverbBufferBytes()` derives the buffer
// size from the preset's delay fields, so a longer echo genuinely costs more ARAM — that is the hardware's own
// behaviour, not an approximation invented for the display. Reverb is not implemented yet, so this is currently
// zero; the arithmetic and the row are in place so the number arrives when the feature does rather than the
// display needing a rethink.
//
// IT IS A BAR WITH A LIMIT MARK, as asked — "The meter should be a bar, and it should show indicators inside of
// it". The fill is the used fraction and the mark is at the hilt, so an over-budget song is visible as a bar
// past its own mark rather than as a number the user has to compare in their head.

#pragma once

#include "theme.h"

#include <QFrame>

#include <cstdint>

class QLabel;

namespace akseq::ui {

// HOW A USED/LIMIT PAIR READS AGAINST THE SELECTED OUTPUT TARGET (docs/87 §3).
//
// The user's rule, 2026-10-18: the ARAM figures are shown as `used / limit (percent)` where the limit is the
// output target's own sample memory, and "499K / 64K (780%)" has the 499K and the 780% red, while "anywhere
// between 60 to 64K would be yellow". That is two thresholds on the SAME ratio, so they live in ONE function:
// the ribbon's pane, its bar's rim and the Songs tab's card all classify the figures here rather than each
// comparing used and limit their own way (which is how the same numbers grow two colours).
//
// `NearLimit` is the top 6.25% of the budget, which is the user's "between 60 to 64K" for a 64 KiB limit and
// scales with whatever limit the target declares (a 512 KiB target is yellow from 480 KiB).
enum class AramBudgetState : std::uint8_t {
  Normal = 0,
  NearLimit = 1,
  OverLimit = 2,
};

[[nodiscard]] AramBudgetState aramBudgetState(long long usedBytes, long long limitBytes) noexcept;

class AramMeter : public QWidget {
 public:
  explicit AramMeter(const Theme& theme, QWidget* parent = nullptr);
  // `usedBytes` is the total; the parts are kept so the bar can show WHAT is filling it rather than only that
  // it is full — a budget is only useful if it says which part to reduce. `limitBytes` is the driver's, and a
  // limit of zero means "this driver declares no memory model", drawn as an empty trough: a system with no
  // sample RAM cannot be full. `driverRuntimeBytes` is the estimated share and may be zero.
  void setUsage(long long usedBytes, long long limitBytes, long long samplesBytes, long long opcodeBytes,
                long long driverRuntimeBytes = 0, long long echoBytes = 0);
  [[nodiscard]] long long usedBytes() const { return usedBytes_; }
  [[nodiscard]] long long limitBytes() const { return limitBytes_; }
  // 0..1, clamped, for the report and the headless check.
  [[nodiscard]] double fraction() const;

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  Theme theme_;
  long long usedBytes_ = 0;
  long long limitBytes_ = 0;
  long long samplesBytes_ = 0;
  long long opcodeBytes_ = 0;
  long long driverRuntimeBytes_ = 0;
  long long echoBytes_ = 0;
};

// THE PANE. Its own bordered frame, holding the label, the bar and the numeric readout, for the same reason the
// transport's data and meter panes are frames: a group of related readouts reads as one instrument only when it
// has a boundary. The user asked for "another pane at the top", so the boundary is part of the request.
class AramPane : public QFrame {
 public:
  explicit AramPane(const Theme& theme, QWidget* parent = nullptr);

  void setUsage(long long usedBytes, long long limitBytes, long long samplesBytes, long long opcodeBytes,
                long long driverRuntimeBytes = 0, long long echoBytes = 0);
  // The driver's name, so the limit is attributable: "512K" means little without knowing it is the PlayStation,
  // and "64K" without knowing it is the Super Famicom.
  void setDriverLabel(const QString& driverName);
  // WHAT THE SAMPLE FIGURE IS MADE OF, for its hint: the whole loaded bank's sample bytes (the imported library
  // for an FF5/FF6 import), how many articulations this song's programs select, how many the bank holds, and how
  // many of the song's programs select no sample at all. The pane's own number is the SONG's, and these are how
  // a reader can tell it apart from the library's rather than having to trust the label.
  void setSampleDetail(long long libraryBytes, int songArticulations, int bankArticulations, int unmappedPrograms);

  // RE-RESOLVE EVERY WORD THIS PANE OWNS, from the values it last held. A language switch does not call
  // `setUsage` again, so without this the ARAM breakdown keeps whichever language the pane was first filled
  // in — English, at launch (docs/21).
  void retranslate();

  [[nodiscard]] AramMeter* meter() const { return meter_; }
  [[nodiscard]] QString readoutText() const;
  // WHICH BUDGET STATE THE FIGURES ARE IN, from the last `setUsage` — the same predicate the colours are
  // painted from, exposed so `--report` can print the state a screenshot shows instead of re-deriving it.
  [[nodiscard]] AramBudgetState budgetState() const { return budgetState_; }
  // HOW MANY BREAKDOWN CELLS FIT, decided from the pane's own width rather than from its contents. The pane is
  // a fixed 208 px in the ribbon; at the default 800 px window the row cannot hold that next to a two-row
  // channel strip, and the pane's right edge (and the readout the user asked about) is what gets clipped. The
  // pane therefore drops the driver cell — the one part that is an estimate and usually reads 0K — below the
  // width where four cells stop fitting, and gains it back when the window is wide. Same numbers, fewer cells,
  // never a narrower pane that clips the figure that matters.
  [[nodiscard]] bool driverCellVisible() const;
  // The two widths a check needs to see: the width the layout actually gave the pane, and the width its own
  // contents need. A pane whose `width()` is below its content's is the clipping case, and it cannot be seen
  // from a readout string alone (a clipped label still holds its full text).
  [[nodiscard]] int naturalWidth() const { return sizeHint().width(); }
  [[nodiscard]] int ownWidth() const { return width(); }

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  // Re-applies the breakdown sentence from the remembered parts, so `setUsage` and `retranslate` share ONE
  // computation instead of two that can drift apart.
  void applyBreakdown();

  Theme theme_;
  QLabel* title_ = nullptr;
  QLabel* readout_ = nullptr;
  AramMeter* meter_ = nullptr;
  // THE FOUR CELLS, in the order the bar fills them: samples, opcodes, the driver's own runtime, echo. The
  // driver cell is narrow and reads 0K until something measures the share — the honest value for an estimate
  // nothing has measured, rather than a number invented to fill the cell.
  QLabel* samplesVal_ = nullptr;
  QLabel* opcodesVal_ = nullptr;
  QLabel* driverVal_ = nullptr;
  QLabel* echoVal_ = nullptr;
  QWidget* samplesCol_ = nullptr;
  QWidget* opcodesCol_ = nullptr;
  QWidget* driverCol_ = nullptr;
  QWidget* echoCol_ = nullptr;
  // REMEMBERED VALUES, so a language change can re-word the pane without a fresh load.
  long long usedBytes_ = 0;
  long long limitBytes_ = 0;
  // THE PLAIN FIGURES, kept beside the label because the label may be RICH TEXT when the figures are
  // coloured (`499K` red, `64K` normal, `780%` red). A report that read `QLabel::text()` would print the
  // markup; this is the sentence the user actually reads.
  QString readoutPlain_;
  AramBudgetState budgetState_ = AramBudgetState::Normal;
  long long samplesBytes_ = 0;
  long long opcodeBytes_ = 0;
  long long driverRuntimeBytes_ = 0;
  long long echoBytes_ = 0;
  // The library total and what the song's sample figure is made of, for the samples hint. Zero means "not told",
  // which is the unloaded state.
  long long libraryBytes_ = 0;
  int songArticulations_ = 0;
  int bankArticulations_ = 0;
  int unmappedPrograms_ = 0;
  QString driverName_;
  // WHETHER THE FOURTH (driver) CELL IS DRAWN, remembered rather than asked of the widget: `isVisible()` is
  // false for any widget whose top-level is not yet shown, which is the whole time `--report` runs, so reading
  // it back would report "hidden" at every width. The decision is a fact about the room the pane has.
  bool driverCellShown_ = true;
};

}  // namespace akseq::ui
