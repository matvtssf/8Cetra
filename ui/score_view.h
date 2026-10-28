// The Score (sheet-music) view — docs/149.
//
// A page of wrapped systems, not a scrolling timeline: the layout comes from `akseq::view::buildScoreLayout`
// (core, Qt-free) and this file only paints it. The user's two requirements that shape the header are here:
// a `Group by` control that switches Channel / Instrument / Part, and the song title centred at the top of
// the page.
//
// THE VIEW DOES NOT RE-DERIVE ANY MUSICAL FACT. Bars, ties, beams, rests, clefs, accidentals and every effect
// annotation are decided in core and asserted by `tests/score_layout.cpp`; the painter reads their geometry.
// The one thing it owns is PIXELS: where a glyph sits in its box and which words the tooltip shows.

#pragma once

#include "theme.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/timeline_expand.h"

#include <QWidget>

#include <cstdint>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QToolButton;

namespace akseq::ui {

class ScoreCanvas;

class ScoreView : public QWidget {
  Q_OBJECT

 public:
  explicit ScoreView(const Theme& theme, QWidget* parent = nullptr);
  ~ScoreView() override;

  // The MODEL timeline: one pass, with counted loops as repeat marks. The title is the song's name.
  void setSequence(const akseq::codec::akao::Sequence* sequence, const QString& title);
  // The instrument names by program, from the loaded bank's own vocabulary. Without these the page can only
  // say "Program 46", which is what the user reported (2026-10-26).
  void setProgramNames(std::vector<std::string> names);
  // The MUSIC timeline, for the playhead only. The page is notated once; the playhead runs the expanded
  // clock, so the mapping between the two is explicit rather than a proportion that drifts after a loop.
  void setTimeline(const akseq::play::ExpandedTimeline* timeline);
  void setPlayheadTick(std::int32_t musicTick);
  void setTheme(const Theme& theme);
  // Drive the header bar without a mouse, for a headless screenshot/check: 0 Channel, 1 Instrument, 2 Part;
  // partIndex is the chooser's data value (-1 every part); key 0 none, 1 auto.
  void setGroupingForCheck(int grouping);
  void setPartForCheck(int partIndex);
  void setKeyForCheck(int keyMode);
  void setDensityForCheck(int density);
  void setResolutionForCheck(int resolution);
  void setEffectsForCheck(bool on);
  void setInstChangesForCheck(bool on);
  // Re-resolve every word this page owns after a runtime language switch (docs/21).
  void retranslate();
  // Printable facts for a headless check: systems, staves, notes, rests, annotations, meter state.
  [[nodiscard]] std::string report() const;
  // Print the score's sheets: an in-app print preview first, then the printer from the preview's toolbar.
  void printPage();
  // Render the score's sheets to a PDF without any dialog (the `--score-print-pdf` seam): the print path the
  // preview and the printer share, made measurable. "score PDF: ..." line; FAILED when print support is
  // missing or the render failed.
  [[nodiscard]] std::string printPdfForCheck(const QString& path);
  // The print preview dialog itself, built for a capture (`--shot-dialog scoreprint`): the same dialog the
  // Print button opens. Returns null when print support is missing.
  [[nodiscard]] QWidget* makePrintPreviewForCheck(QWidget* parent);
  // The effect inspector, built for a capture (`--shot-dialog score-inspector`). Returns null when the page
  // has no effect annotation to inspect. The caller shows it; the dialog is the one a chip click opens.
  [[nodiscard]] QWidget* makeInspectorForCheck(QWidget* parent) const;

 signals:
  // A click on the page. The tick is on the MUSIC timeline, the one the transport and Player use.
  void seekRequested(std::int32_t musicTick);
  // A click on a notehead: audition the note's own track and key through the shell's audition path.
  void noteAuditionRequested(int track, int key);
  // The inspector's "Show in Sequencer" button: the shell selects this track and opens the rack's tab so the
  // same effect can be seen in the editor that owns it.
  void effectRackRequested(int track);

 private:
  Theme theme_;
  ScoreCanvas* canvas_ = nullptr;
  QComboBox* group_ = nullptr;
  QComboBox* clef_ = nullptr;
  // THE "SHOW" CHOOSER: All, or one channel/instrument from the current grouping. The user's request: with
  // Channel or Instrument chosen, pick WHICH one and the page shows only that one.
  QComboBox* part_ = nullptr;
  QLabel* partLabel_ = nullptr;
  // THE KEY CONTROL. None is the honest default (the format stores no key); Auto draws the estimated signature.
  QComboBox* key_ = nullptr;
  QLabel* keyLabel_ = nullptr;
  // DENSITY / RESOLUTION CONTROL: Compact (shows more notes!), Normal, Spacious.
  QComboBox* density_ = nullptr;
  QLabel* densityLabel_ = nullptr;
  // RHYTHM RESOLUTION (Cakewalk-style time division): 1/4 (normal), 1/8 (2x speed), 1/16 (4x speed), etc.
  QComboBox* resolution_ = nullptr;
  QLabel* resolutionLabel_ = nullptr;
  // TOGGLE BUTTONS styled identically to TrackerView (highlighted when on, unhighlighted when off):
  QToolButton* effectsBtn_ = nullptr;
  QToolButton* instChangesBtn_ = nullptr;
  // THE PRINT BUTTON, at the far right of the bar (the user, 2026-10-28). A quick throw-in by request: it
  // opens the printer dialog and prints the score's sheets; see ScoreCanvas::printSheets for what it does
  // and does not do (no preview, margins page or PDF path yet).
  QToolButton* printBtn_ = nullptr;
  QLabel* titleLabel_ = nullptr;
  QLabel* groupLabel_ = nullptr;
  QLabel* clefLabel_ = nullptr;
  // Rebuild the part chooser from the layout's part list, keeping the current choice when it still exists.
  void refreshPartChooser();
  // The combo's current data (-1 = All).
  [[nodiscard]] int chosenPartFilter() const;
};

}  // namespace akseq::ui
