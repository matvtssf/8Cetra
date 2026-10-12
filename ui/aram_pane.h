// AramPane — the audio RAM budget, as a bar (docs/17 §17.9.45).
//
// WHAT IT SHOWS. How much of the music system's sample RAM this song occupies, against the limit the DRIVER
// imposes. The limit is not a constant here: the user named the two cases exactly — "if it's an SNES/SFC, 64K is
// the limit. If it's PSF, it's 512K" — and both are already facts in the driver registry
// (`budget.aramBytes`: 512 KiB for ff7/ff8/ff9, 64 KiB for the Super Famicom line), so this reads them rather
// than carrying a second copy that could drift.
//
// WHAT IT COUNTS. Used bytes, not the file's size:
//
//   * the sample bank's own bytes — the real quantity, measured from the parsed bank;
//   * the sequence's opcodes (`Sequence::size`), which is why "if the musical sequence gets large, it should
//     affect the used memory" holds: a longer song is literally more bytes here;
//   * the driver's estimated footprint;
//   * the echo/reverb delay line, when one exists.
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

class QLabel;

namespace akseq::ui {

class AramMeter : public QWidget {
 public:
  explicit AramMeter(const Theme& theme, QWidget* parent = nullptr);
  // `usedBytes` is the total; the parts are kept so the bar can show WHAT is filling it rather than only that
  // it is full — a budget is only useful if it says which part to reduce. `limitBytes` is the driver's, and a
  // limit of zero means "this driver declares no memory model", drawn as an empty trough: a system with no
  // sample RAM cannot be full.
  void setUsage(long long usedBytes, long long limitBytes, long long bankBytes, long long opcodeBytes,
                long long echoBytes);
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
  long long bankBytes_ = 0;
  long long opcodeBytes_ = 0;
  long long echoBytes_ = 0;
};

// THE PANE. Its own bordered frame, holding the label, the bar and the numeric readout, for the same reason the
// transport's data and meter panes are frames: a group of related readouts reads as one instrument only when it
// has a boundary. The user asked for "another pane at the top", so the boundary is part of the request.
class AramPane : public QFrame {
 public:
  explicit AramPane(const Theme& theme, QWidget* parent = nullptr);

  void setUsage(long long usedBytes, long long limitBytes, long long bankBytes, long long opcodeBytes,
                long long echoBytes);
  // The driver's name, so the limit is attributable: "512K" means little without knowing it is the PlayStation,
  // and "64K" without knowing it is the Super Famicom.
  void setDriverLabel(const QString& driverName);
  // Words the pane title's TOOLTIP when the budget shown is the target's rather than the source's, which is
  // the state the user mistook for a fact about their Super Famicom song. Renders nothing when a bank from
  // the song's own source IS loaded, because then the number is not surprising.
  void applyTargetOnlyNote();

  // RE-RESOLVE EVERY WORD THIS PANE OWNS, from the values it last held. A language switch does not call
  // `setUsage` again, so without this the ARAM breakdown keeps whichever language the pane was first filled
  // in — English, at launch (docs/21).
  void retranslate();

  [[nodiscard]] AramMeter* meter() const { return meter_; }
  [[nodiscard]] QString readoutText() const;

 private:
  // Re-applies the breakdown sentence from the remembered parts, so `setUsage` and `retranslate` share ONE
  // computation instead of two that can drift apart.
  void applyBreakdown();

  Theme theme_;
  QLabel* title_ = nullptr;
  QLabel* readout_ = nullptr;
  AramMeter* meter_ = nullptr;
  // 3-column table for samples, opcodes, and echo
  QLabel* samplesVal_ = nullptr;
  QLabel* opcodesVal_ = nullptr;
  QLabel* echoVal_ = nullptr;
  QWidget* samplesCol_ = nullptr;
  QWidget* opcodesCol_ = nullptr;
  QWidget* echoCol_ = nullptr;
  // REMEMBERED VALUES, so a language change can re-word the pane without a fresh load.
  long long usedBytes_ = 0;
  long long limitBytes_ = 0;
  long long bankBytes_ = 0;
  long long opcodeBytes_ = 0;
  long long echoBytes_ = 0;
  QString driverName_;
};

}  // namespace akseq::ui
