// KeyboardPane — 88 keys, with the track's sounding notes lit, click-to-audition, the sample number each
// key is served by, and velocity drawn from the press depth (docs/17 Q5; docs/19 items 3 and 4).
//
// Geometry follows the Win32 shell's in one respect and CORRECTS it in another. A real keyboard stacks the
// WHITE keys edge to edge across the full width and draws the BLACK keys OVER them, shorter and narrower,
// straddling the boundary between two white keys. That is also why hit-testing must test black keys FIRST: a
// click on a black key is inside the white key underneath it, so the white test would win and the wrong note
// would sound.
//
// ⚠ THE CORRECTION: white keys used to be given one slot each OUT OF THE 88 (as the Win32 shell did,
// app/main.cpp:4236). White keys then covered 59% of the key bed and the rest was gaps — a comb, not a
// keyboard, and every white key was ~8px wide, which is too narrow to hold a sample number. They now divide
// the bed by the WHITE-KEY COUNT (52) and tile it, which is what makes the numbers fit as well as what makes
// it look like a piano.
//
// ONE LAYOUT, TWO CONSUMERS. `whiteRect_`/`blackRect_` decide the PAINTING and the HIT TEST, so a black key
// drawn to the bottom of the key bed is not only wrong to look at, it is a wrong CLICK TARGET — the part of
// it that should not exist would resolve to that key instead of the white key behind it.
// `kBlackHeightPercent` is the single number both of them use.
//
// VELOCITY IS THE PRESS DEPTH, AND IT IS NOW DRAWN. The user could not identify a decoration on this pane
// (docs/19: "I'm not sure what the green lines are"), so the rule is stated in three places at once: the
// press marks the key AT the depth used, the velocity that depth produced is printed on the key, and the
// hint line above the key bed spells the rule out with the live number in it (catalog
// `keyboard.velocity`). `velocityAtY` is the ONE function that produces it, so the press path and the
// report cannot end up describing different rules.
//
// The lit keys come from the model, not from a guess: the caller passes the notes actually sounding on the
// selected track at the playhead tick, so the keyboard agrees with the notation rather than approximating
// it.

#pragma once

#include "theme.h"

#include <QWidget>

#include <set>
#include <vector>

class QLabel;

namespace akseq::ui {

class KeyboardPane : public QWidget {
  Q_OBJECT

 public:
  explicit KeyboardPane(const Theme& theme, QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  // A real piano's range: A0 (21) to C8 (108), 88 keys. One constant for both the loop that draws them
  // and the array that stores them, so the two cannot disagree.
  static constexpr int kFirstKey = 21;
  static constexpr int kKeyCount = 88;

  // The notes sounding on the selected track right now. A set, because two events can share a key and
  // counting them would only ever be used as "is it lit".
  void setSoundingKeys(const std::set<int>& keys);

  // WHICH SAMPLE SERVES WHICH KEYS, as a RANGE LIST. FF7 assigns one articulation to the whole keyboard,
  // so this is normally one entry covering [21,108] — but the type is a list of ranges rather than a
  // single id because FF8/FF9 assign per key, and docs/19 requires the DATA PATH to express that later
  // ("keep the data path able to express a per-key-range assignment later, but do not build that UI
  // yet"). Nothing in the painting or the hit test assumes one entry.
  struct KeyAssignment {
    int firstKey = 0;   // inclusive MIDI key
    int lastKey = 0;    // inclusive
    int sampleId = -1;  // the bank's articulation index serving that range
  };
  void setKeyAssignments(const std::vector<KeyAssignment>& assignments);
  [[nodiscard]] const std::vector<KeyAssignment>& keyAssignments() const { return assignments_; }
  // The sample id serving a key, or -1 when nothing is assigned to it.
  [[nodiscard]] int sampleForKey(int key) const;
  // HOW MANY KEYS ACTUALLY DRAW A NUMBER. A number is only drawn where it FITS — a black key is ~5px wide
  // at a body width and cannot hold "#12" — so this is measured during layout rather than asserted, and the
  // report can tell "no assignment" apart from "the label did not fit". `catalogFormCount` is how many keys
  // got the catalog's own `sample.number` ("#id"); the rest got the bare number, which is the same kind of
  // technical identifier as the octave's "C4" and is what fits on a narrow key. The two are counted apart
  // because they are different claims about legibility.
  [[nodiscard]] int numberedKeyCount() const { return numberedKeys_; }
  [[nodiscard]] int numberedWhiteCount() const { return numberedWhite_; }
  [[nodiscard]] int numberedBlackCount() const { return numberedBlack_; }
  [[nodiscard]] int numberedCatalogFormCount() const { return numberedCatalogForm_; }
  [[nodiscard]] int numberedCompactFormCount() const { return numberedCompact_; }
  // WHY A BLACK KEY CARRIES NO NUMBER, as two widths: the key's own width, and what the shortest possible
  // label needs at the theme's smallest size. `black=0` alone cannot distinguish "too narrow for any digit"
  // from "never asked", and those need different fixes. The white-key accessor below already exists for the
  // same reason — `paneWidth / whiteKeys` overstates it by ~70%, which is the number a fit test turns on.
  [[nodiscard]] int blackKeyMaxWidth() const { return blackKeyMinW_; }
  [[nodiscard]] int blackLabelNeedWidth() const { return blackLabelNeedW_; }
  // The actual width of a WHITE KEY RECT. Not `paneWidth / whiteKeys` alone: this is the rect's own width,
  // because that is the number a label-fit test turns on. It was `paneWidth / whiteKeys` overstating the key
  // by about 70% while white keys were laid one per slot of the 88 — see `layoutKeys` for why they are now
  // tiled edge to edge instead, which is what makes both the keyboard read as a keyboard and the sample
  // numbers fit (whiteKeyW=14, numberedKeys=88/88).
  [[nodiscard]] int whiteKeyWidth() const;

  // The key a click last chose, or -1. Exposed so a check can read what the hit test resolved.
  [[nodiscard]] int pressedKey() const { return pressedKey_; }
  // The velocity the last press produced, the depth it came from (0 = the very top of the key, 1 = the
  // bottom) and where on the key it landed. Reported so "a deeper press is a higher velocity" is a
  // NUMBER rather than an adjective.
  [[nodiscard]] int lastVelocity() const { return lastVelocity_; }
  [[nodiscard]] double lastDepth() const { return lastDepth_; }
  [[nodiscard]] int lastPressY() const { return pressY_; }
  // The velocity a press at this y inside this key produces. THE ONE RULE: the press handler calls it and
  // so does the report, so the number reported cannot describe a different mapping from the one the mouse
  // follows.
  [[nodiscard]] int velocityAtY(int key, int y) const;
  // The key bed's own heights, so a check can compare the black key against the white one it sits on.
  // They are the layout's numbers, which are also the painting's and the hit test's.
  [[nodiscard]] int whiteKeyHeight() const;
  [[nodiscard]] int blackKeyHeight() const;
  // Where a key is, for a check that hit-testing and drawing agree. Returns an empty rect for a key
  // outside the range.
  [[nodiscard]] QRect keyRect(int key) const;
  // Which key contains a point: BLACK KEYS FIRST, for the reason in the header.
  [[nodiscard]] int keyAt(const QPoint& pos) const;

  // Visual velocity meter is hidden by default; can be enabled for debugging.
  void setShowVelocityMeter(bool show);
  [[nodiscard]] bool showVelocityMeter() const { return showVelocityMeter_; }

  // Check / test helpers to simulate pressing and releasing a key.
  void auditionKeyPressForCheck(int key, int velocity = 100);
  void auditionKeyReleaseForCheck(int key);

 signals:
  void keyPressed(int key, int velocity);
  void keyReleased(int key);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;

 private:
  [[nodiscard]] static bool isBlackKey(int key) noexcept;
  [[nodiscard]] QRect whiteKeyRect(int index) const;
  [[nodiscard]] QRect blackKeyRect(int index) const;
  // The label drawn on a key, and the font size delta that makes it fit. The catalog's own form
  // (`sample.number`, "#id") is tried first, then the bare number — the same class of technical identifier
  // the octave label "C4" already is — and each at the theme's own two smallest sizes. Empty when nothing
  // fits, which is a real answer on a 5px black key rather than a reason to clip half a number.
  [[nodiscard]] QString fittedKeyLabel(int key, const QRect& r, int* pointDelta) const;
  // Paint that label on a key, when it fits there. One function for the white and the black pass, so both
  // ask the same question `measureNumberedKeys` answered.
  void drawSampleNumber(QPainter& p, int key, const QRect& r) const;
  void layoutKeys();
  // How many keys can carry a label at the current width and font. Kept apart from the painting so the
  // report measures the same question the painting asks.
  void measureNumberedKeys();

  Theme theme_ = Theme::dark();
  std::set<int> sounding_;
  std::vector<KeyAssignment> assignments_;
  int pressedKey_ = -1;
  // The key and depth of the LAST press, kept after the button is released so the velocity marker stays on
  // screen to be read. `pressedKey_` is the live one; these are what the marker falls back to.
  int lastKey_ = -1;
  int lastVelocity_ = 0;
  double lastDepth_ = 0.0;
  int pressY_ = -1;
  int numberedKeys_ = 0;
  int numberedWhite_ = 0;
  int numberedBlack_ = 0;
  int numberedCatalogForm_ = 0;
  int numberedCompact_ = 0;
  int blackKeyMinW_ = 0;
  int blackLabelNeedW_ = 0;
  QRect whiteRect_[kKeyCount];
  QRect blackRect_[kKeyCount];
  bool laidOut_ = false;
  bool showVelocityMeter_ = false;
};

}  // namespace akseq::ui
