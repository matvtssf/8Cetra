#include "keyboard_pane.h"

#include "akseq/loc/loc.h"  // akseq::loc::tr — the sample number and the velocity hint are catalog text

#include <QFontMetrics>
#include <QPainter>
#include <QResizeEvent>

#include <algorithm>
#include <array>
#include <utility>

namespace akseq::ui {

namespace {
// The white keys are the full depth of the keyboard; the black keys are shorter and sit ON them, which
// is what makes a keyboard read as a keyboard rather than as a row of equal bars.
constexpr int kWhiteHeight = 78;
// THE BLACK KEY IS SHORT, AND THIS IS THE ONLY NUMBER THAT SAYS SO. It decides the drawn rect AND the
// hit-test rect (they are the same array), so a black key that reached the bottom of the key bed would
// also STEAL clicks from the white key behind it in a region where that key is supposed to be visible
// and playable. docs/19 item 3 puts the range at "the upper ~60-65% of the white key height".
constexpr int kBlackHeightPercent = 62;
static_assert(kBlackHeightPercent >= 60 && kBlackHeightPercent <= 65,
              "docs/19 item 3: a black key occupies the upper 60-65% of the white key, no more");
// A real piano's black key is a little over half a white key's WIDTH (58%), centred on the boundary between
// the two white keys it sits between. Getting this wrong is what makes a key bed read as a row of bars.
constexpr int kBlackWidthPercent = 58;
constexpr int kTopMargin = 6;
// The hint line lives ABOVE the key bed and explains the velocity rule in words, with the live number in
// it. It is a strip of its own rather than text on a key: a key is the thing being played and cannot also
// be the legend.
constexpr int kHintHeight = 15;
constexpr int kSideMargin = 6;

// THE SAMPLE COLOUR BAND, at the foot of every coloured key. It is an INSET stripe - 2px from each side
// and 2px from the bottom - so it reads as something drawn ON the key rather than as the key's own bottom
// border, and 3px tall so it survives on the narrowest black key that can hold one at all.
constexpr int kColourBandHeight = 3;
constexpr int kColourBandInset = 2;
// The sample number's BASELINE sits this far above the key's bottom: the band's 2 + 3px plus one clear row
// between the band and the ink. A baseline, not a centred box: the labels are digits and '#', whose ink ends
// exactly on the baseline, so this is the number's own bottom edge and `numberBottomGap()` can be measured.
constexpr int kNumberBottomMargin = kColourBandInset + kColourBandHeight + 1;
// 12% of 255, rounded. A range-aid on WHITE keys only: the band is the exact statement of the sample, and
// the key's own surface - plain, pressed accent or sounding accent - has to stay the dominant read.
constexpr int kFaceTintAlpha = 31;

// The stripe a key's sample colour is drawn in, or an empty rect when the key is too narrow to hold one.
// ONE function for the painter and for `measureSampleColours`, so a key cannot be counted as coloured and
// then painted plain (or the other way round).
QRect colourBandRect(const QRect& keyRect) {
  if (!keyRect.isValid()) return QRect();
  const int w = keyRect.width() - kColourBandInset * 2;
  if (w < 1) return QRect();
  return QRect(keyRect.left() + kColourBandInset,
               keyRect.bottom() - kColourBandInset - kColourBandHeight + 1, w, kColourBandHeight);
}

// The baseline a key's sample number is drawn on. Digits have no descender, so the baseline IS the ink's
// bottom; `numberBottomGap()` and the painter both take it from here rather than each doing the arithmetic.
int sampleNumberBaseline(const QRect& keyRect) {
  return keyRect.bottom() - kNumberBottomMargin;
}
}  // namespace

KeyboardPane::KeyboardPane(const Theme& theme, QWidget* parent) : QWidget(parent) {
  theme_ = theme;
  setMinimumHeight(kHintHeight + kTopMargin + kWhiteHeight + kTopMargin + 8);
  setMouseTracking(false);
  // The velocity hint names the last velocity played, so the pane has something to say before the first
  // click rather than reading "0 of 127" — 0 is not a velocity this pane can produce. 100 is the value the
  // pane used for every press before the depth rule existed, so the initial readout is the old behaviour
  // stated out loud rather than a number invented for the occasion.
  lastVelocity_ = 100;
}

void KeyboardPane::setTheme(const Theme& theme) {
  theme_ = theme;
  // The measured label fit depends on the FONT the theme hands out, so a theme change re-measures it rather
  // than leaving a count that described the previous font in the report.
  measureNumberedKeys();
  update();
}

void KeyboardPane::setShowVelocityMeter(bool show) {
  if (showVelocityMeter_ != show) {
    showVelocityMeter_ = show;
    update();
  }
}

void KeyboardPane::auditionKeyPressForCheck(int key, int velocity) {
  pressedKey_ = key;
  lastVelocity_ = velocity;
  lastKey_ = key;
  update();
  emit keyPressed(key, velocity);
}

void KeyboardPane::auditionKeyReleaseForCheck(int key) {
  if (pressedKey_ >= 0) {
    const int k = pressedKey_;
    pressedKey_ = -1;
    update();
    emit keyReleased(k);
  } else {
    emit keyReleased(key);
  }
}

bool KeyboardPane::isBlackKey(int key) noexcept {
  // The pitch classes with a black key above them: C#, D#, F#, G#, A#. Written as a switch rather than
  // an arithmetic trick because the pattern is not uniform — that is the whole reason a keyboard has the
  // shape it does — and a formula that "works" for most keys is how one key ends up drawn wrong.
  switch (key % 12) {
    case 1: case 3: case 6: case 8: case 10:
      return true;
    default:
      return false;
  }
}

void KeyboardPane::layoutKeys() {
  const int left = kSideMargin;
  const int right = std::max(left + 1, width() - kSideMargin);
  const int sheetWidth = right - left;
  // The hint strip is above the key bed, so the bed starts below it.
  const int whiteTop = kHintHeight + kTopMargin;
  const int whiteBottom = whiteTop + kWhiteHeight;
  const int blackBottom = whiteTop + kWhiteHeight * kBlackHeightPercent / 100;

  // COUNTED, not assumed. The 88-key range has 52 white keys, and everything below divides the bed by that
  // number rather than by 88.
  int whiteCount = 0;
  for (int i = 0; i < kKeyCount; ++i) {
    if (!isBlackKey(kFirstKey + i)) ++whiteCount;
  }
  if (whiteCount <= 0) {
    for (int i = 0; i < kKeyCount; ++i) whiteRect_[i] = blackRect_[i] = QRect();
    laidOut_ = true;
    measureNumberedKeys();
    return;
  }

  // ⚠ THE WHITE KEYS TILE THE KEY BED, EDGE TO EDGE, AND THAT IS THE FIX.
  //
  // The previous version placed each white key in ITS OWN SLOT OF THE 88 — `sheetWidth * i / 88` — which
  // reads correctly only while the neighbouring slot is also white. Wherever a black key follows, the white
  // key occupied one slot, the black key's slot stayed EMPTY, and the next white key began a slot later: 52
  // white keys covered 59% of the bed and the other 41% was gaps. That is what "the keyboard is broken - it
  // does not look like a keyboard" describes, and it also left every white key at ~8px, which is why no key
  // could carry its sample number.
  //
  // A piano's white keys are all the same width and touch; the black keys sit ON their boundaries. So the
  // index that divides the bed is the WHITE-KEY COUNT, not the key count. (The Win32 shell had the same
  // one-slot-per-white-key bug — app/main.cpp:4236 — which is why its own comment claiming the keys are
  // laid "edge to edge, so there is never a gap between two of them" was not true of its code either.)
  int white = 0;
  for (int i = 0; i < kKeyCount; ++i) {
    const int key = kFirstKey + i;
    if (isBlackKey(key)) {
      whiteRect_[i] = QRect();
      continue;
    }
    const int x0 = left + sheetWidth * white / whiteCount;
    const int x1 = std::max(x0 + 1, left + sheetWidth * (white + 1) / whiteCount);
    whiteRect_[i] = QRect(x0, whiteTop, x1 - x0, whiteBottom - whiteTop);
    ++white;
  }

  // Then the black keys, ON the boundary between the two white keys they belong between — which is where the
  // white index the loop has reached points, because that index IS the right-hand neighbour. They are
  // narrower than a white key and shorter than it, which is the whole shape of a piano.
  const int whiteKeyWidth = sheetWidth / whiteCount;
  const int halfBlack =
      std::max(2, whiteKeyWidth * kBlackWidthPercent / 200);  // a CENTRED width, so half of it
  white = 0;
  for (int i = 0; i < kKeyCount; ++i) {
    const int key = kFirstKey + i;
    if (!isBlackKey(key)) {
      blackRect_[i] = QRect();
      ++white;
      continue;
    }
    const int centre = left + sheetWidth * white / whiteCount;
    blackRect_[i] = QRect(centre - halfBlack, whiteTop, halfBlack * 2, blackBottom - whiteTop);
  }

  laidOut_ = true;
  measureNumberedKeys();
}

void KeyboardPane::measureSampleColours() {
  // THE ONE RESOLUTION OF A KEY'S SAMPLE COLOUR, from the same assignment, provider and RECT the painter
  // reads. Doing it here rather than in `paintEvent` is what keeps four consumers in step: the band, the
  // number's ink, the white-key wash and the readback accessors. A key is left invalid - "paints none" -
  // when there is no provider, no assignment, or the provider has no colour for that sample, and then the
  // pane draws exactly the key it drew before this API existed.
  int coloured = 0;
  for (int i = 0; i < kKeyCount; ++i) {
    resolvedColour_[i] = QColor();
    if (!sampleColourProvider_) continue;
    const int key = kFirstKey + i;
    const int sample = sampleForKey(key);
    // An unassigned key is not offered to the provider at all: it has no sample to colour, and a key that
    // painted a colour while nothing is assigned would read as assigned.
    if (sample < 0) continue;
    const QColor colour = sampleColourProvider_(sample);
    if (!colour.isValid()) continue;
    resolvedColour_[i] = colour;
    const QRect r = isBlackKey(key) ? blackRect_[i] : whiteRect_[i];
    if (colourBandRect(r).isValid()) ++coloured;
  }
  sampleColouredKeys_ = coloured;
}

void KeyboardPane::measureNumberedKeys() {
  // "The keys must show the SAMPLE NUMBER" (docs/19 item 3) is bounded by arithmetic, not by intent: 88 keys
  // across a pane a few hundred pixels wide leaves ~9px for a white key and ~5px for a black one, and "#12"
  // does not fit in either. So the count is MEASURED here — from the same font, the same rects and the same
  // fit test the painting uses — and reported, because "0 numbered keys" and "no assignment" look identical
  // otherwise. The catalog's form and the bare number are counted apart: they are different claims about how
  // legible the number is.
  numberedKeys_ = numberedWhite_ = numberedBlack_ = 0;
  numberedCatalogForm_ = numberedCompact_ = 0;
  // The colours live on the same layout-time geometry as the label counts, so resolve them here too: a
  // resize or an assignment change re-measures both, and the two accessor families can never be one
  // change out of step with each other.
  measureSampleColours();
  // The bottom-alignment measurement below needs a label; while none fits this is the honest -1.
  numberBottomGap_ = -1;
  // The widest label that would NOT fit on a black key, and the width available. Reported because
  // `black=0` on its own cannot distinguish "the black keys are too narrow for any digit" from "a black key
  // was never asked" — and those need different fixes. Measured here, from the same font and rect the fit
  // test uses.
  blackKeyMinW_ = 0;
  blackLabelNeedW_ = 0;
  for (int i = 0; i < kKeyCount; ++i) {
    const int key = kFirstKey + i;
    const bool black = isBlackKey(key);
    const QRect r = black ? blackRect_[i] : whiteRect_[i];
    if (!r.isValid()) continue;
    int pointDelta = 0;
    const QString label = fittedKeyLabel(key, r, &pointDelta);
    if (black && r.width() > blackKeyMinW_) {
      blackKeyMinW_ = r.width();
      // What the shortest possible label needs at the smallest size the theme allows — the floor a future
      // layout decision has to clear.
      const QFontMetrics fm(theme_.uiFont(-3));
      blackLabelNeedW_ = fm.horizontalAdvance(QString::number(sampleForKey(key) >= 0 ? sampleForKey(key) : 0)) + 1;
    }
    if (label.isEmpty()) continue;
    ++numberedKeys_;
    if (black) {
      ++numberedBlack_;
    } else {
      ++numberedWhite_;
      // The FIRST numbered white key is the measurement point for the bottom alignment (the keys are walked
      // in pitch order, so this is the lowest numbered one). Taken from the same baseline the painter draws
      // with, so the reported gap describes the screen and not a separate copy of the constants.
      if (numberBottomGap_ < 0) numberBottomGap_ = r.bottom() - sampleNumberBaseline(r);
    }
    if (label.startsWith(QLatin1Char('#'))) {
      ++numberedCatalogForm_;
    } else {
      ++numberedCompact_;
    }
  }
}

void KeyboardPane::setKeyAssignments(const std::vector<KeyAssignment>& assignments) {
  assignments_ = assignments;
  measureNumberedKeys();
  update();
}

void KeyboardPane::setSampleColourProvider(SampleColourProvider provider) {
  // The palette stays the caller's: this pane only asks it, per sample, at layout time. Passing an empty
  // function is the documented way to turn the colouring off again and must restore the plain key look, so
  // the stored colours are re-resolved from scratch - leaving them behind would paint colours the caller
  // has already withdrawn.
  sampleColourProvider_ = std::move(provider);
  measureNumberedKeys();
  update();
}

int KeyboardPane::sampleForKey(int key) const {
  // LAST MATCH WINS would be a rule nobody could predict; FIRST match wins, and the caller supplies ranges
  // in key order. A key outside every range has no sample, which is a real state (an unassigned
  // instrument) and is drawn as nothing rather than as a zero.
  for (const KeyAssignment& a : assignments_) {
    if (key >= a.firstKey && key <= a.lastKey) return a.sampleId;
  }
  return -1;
}

QColor KeyboardPane::sampleColourForKey(int key) const {
  const int index = key - kFirstKey;
  if (index < 0 || index >= kKeyCount) return QColor();
  return resolvedColour_[index];
}

QRect KeyboardPane::whiteKeyRect(int index) const {
  if (index < 0 || index >= kKeyCount) return QRect();
  return whiteRect_[index];
}

QRect KeyboardPane::blackKeyRect(int index) const {
  if (index < 0 || index >= kKeyCount) return QRect();
  return blackRect_[index];
}

QRect KeyboardPane::keyRect(int key) const {
  const int index = key - kFirstKey;
  if (index < 0 || index >= kKeyCount) return QRect();
  if (!laidOut_) return QRect();
  return isBlackKey(key) ? blackRect_[index] : whiteRect_[index];
}

int KeyboardPane::whiteKeyHeight() const {
  // From the LAYOUT, not from a constant: a white key 13px wide is still 78px deep, but if the two ever
  // diverge the report has to describe what was actually built.
  return whiteRect_[0].isValid() ? whiteRect_[0].height() : kWhiteHeight;
}

int KeyboardPane::blackKeyHeight() const {
  for (int i = 0; i < kKeyCount; ++i) {
    if (blackRect_[i].isValid()) return blackRect_[i].height();
  }
  return kWhiteHeight * kBlackHeightPercent / 100;
}

int KeyboardPane::whiteKeyWidth() const {
  return whiteRect_[0].isValid() ? whiteRect_[0].width() : 0;
}

int KeyboardPane::velocityAtY(int key, int y) const {
  const QRect r = keyRect(key);
  if (!r.isValid() || r.height() <= 1) return 100;  // no key bed yet: the pane's own default
  // DEPTH IS MEASURED FROM THE TOP OF THE KEY. docs/19 item 3: "the user: higher = lighter velocity" — so
  // the top of the key is the lightest velocity the pane can produce and the bottom the heaviest, on a
  // straight line in between. The full range is used rather than 40..127, because a mouse has no other
  // expressive control here and a floor of 40 means the top third of every key plays one velocity. The
  // divisor is `height - 1` so the LAST PIXEL of the key is exactly 127 and the first exactly 1: dividing by
  // the height would leave the bottom pixel at 125 and the pane claiming a range it could not produce.
  const int within = std::clamp(y - r.top(), 0, r.height() - 1);
  const int velocity = 1 + within * 126 / (r.height() - 1);
  return std::clamp(velocity, 1, 127);
}

QString KeyboardPane::fittedKeyLabel(int key, const QRect& r, int* pointDelta) const {
  const int sample = sampleForKey(key);
  if (sample < 0 || !r.isValid() || r.width() < 4) return QString();
  // THE CATALOG'S OWN FORM FIRST, then the bare number. `sample.number` is "#{id}" and is what the sample
  // list writes; a key is 5-9px wide, so a bare digit is kept as the fallback — the same class of technical
  // identifier the octave label "C4" already is (L-10), and a sample id is exactly that. Clipping to "+0" or
  // a stray "#" would read as a different sample, which is worse than a smaller number.
  const std::array<QString, 2> candidates = {
      QString::fromStdString(akseq::loc::tr("sample.number", {{"id", std::to_string(sample)}})),
      QString::number(sample),
  };
  // The theme's own two smallest sizes: `uiFont` floors at 6pt deliberately, and a pane may not go below the
  // palette's legibility floor to win a fit.
  for (const QString& text : candidates) {
    for (int delta = -2; delta >= -3; --delta) {
      const QFontMetrics fm(theme_.uiFont(delta));
      if (fm.horizontalAdvance(text) + 1 <= r.width()) {
        if (pointDelta != nullptr) *pointDelta = delta;
        return text;
      }
    }
  }
  return QString();
}

void KeyboardPane::drawSampleNumber(QPainter& p, int key, const QRect& r) const {
  int pointDelta = -2;
  const QString label = fittedKeyLabel(key, r, &pointDelta);
  if (label.isEmpty()) return;
  // The SAME font `measureNumberedKeys` fitted the label with: asking the question twice with a different
  // size is how a label ends up drawn at the width the count said it did not fit. The painter's font is put
  // back on EVERY path — the old version returned from the white-key branch without restoring it, so the
  // octave label drawn after it inherited a key number's size.
  const QFont previous = p.font();
  p.setFont(theme_.uiFont(pointDelta));
  const QFontMetrics fm(p.font());
  // THE SAMPLE'S OWN COLOUR, when the provider resolved one; otherwise the ink that follows the key - dark
  // on a white key, light on a black one - which is the pre-colour behaviour kept as the fallback.
  const QColor sampleColour = resolvedColour_[key - kFirstKey];
  // BOTTOM-ALIGNED: the baseline sits just above the colour band and the label is centred on the key's FULL
  // width. The full width is usable only here, at the foot of the key: the black keys that forced the old
  // top-positioned label to inset away from the key's edges stop at kBlackHeightPercent of the bed, well
  // above this line. That is also what makes `fittedKeyLabel`'s full-width fit test describe what is
  // actually drawn - before, a label it counted as fitting could be clipped by the black-key inset.
  const int textW = fm.horizontalAdvance(label);
  const int x = r.left() + (r.width() - textW) / 2;
  const int baseline = sampleNumberBaseline(r);
  // A ONE-PIXEL DROP SHADOW, white keys only. The sample palette is the piano roll's: brightened in
  // lightness and saturation so it reads on a near-BLACK roll, which leaves its lighter hues (the yellows
  // and greens) at barely one step of contrast against a near-white key - a number in that colour alone
  // would be unreadable, and an unreadable number is the defect this pane exists to avoid. The shadow is
  // the key's own ink token (`keyBlackEdge`), so the number itself is still literally the sample's colour
  // and no colour literal appears here. A black key needs none: the palette was chosen for a dark surface,
  // which is what it is drawn on.
  if (sampleColour.isValid() && !isBlackKey(key)) {
    p.setPen(theme_.keyBlackEdge);
    p.drawText(x + 1, baseline, label);
  }
  p.setPen(sampleColour.isValid() ? sampleColour
                                  : (isBlackKey(key) ? theme_.keyWhiteShadow : theme_.keyBlackEdge));
  p.drawText(x, baseline, label);
  p.setFont(previous);
}

void KeyboardPane::drawOctaveLabel(QPainter& p, int key, const QRect& r) const {
  if (key % 12 != 0) return;
  const QString label = QStringLiteral("C%1").arg(key / 12 - 1);
  // At the TOP of the key, where the sample numbers used to be: both labels are single-line and a key is
  // ~14px wide, so they cannot share the foot of the key on every C. A NOTE LETTER is a technical
  // identifier (L-10), like a register name or a hex value, so this stays a literal rather than a catalog
  // key: "C" is "C" in every locale.
  const QFont previous = p.font();
  // The theme's smallest size: the top of the key is bounded by the black keys standing on its edges, and
  // that is what "C4" has to fit between.
  p.setFont(theme_.uiFont(-3));
  const QFontMetrics fm(p.font());
  // THE LABEL IS BOUNDED BY THE BLACK KEYS, not by the white key's own rectangle. The black keys are drawn
  // AFTER the whites and at the TOP of the bed, which is exactly where this label now goes; a centred label
  // would run under the black key on its right on every C.
  //
  // WHICH SIDE: a black key at `index - 1` is the semitone BELOW this white key and sits on this key's LEFT
  // edge; one at `index + 1` sits on the RIGHT edge. Each edge that carries one is inset by half the drawn
  // black width. C has no black key below it (B is white), so only its right edge is inset; a key between
  // two sharps would have both. This is the same rule the sample number used while it lived at the top.
  const int index = key - kFirstKey;
  // `blackKeyRect()` is the black key's SLIDE hit area (see layoutKeys); the drawn key's half-width is its
  // own `whiteKeyWidth * 58 / 200`, which is the real overlap.
  const int blackHalfW = std::max(1, whiteKeyWidth() * kBlackWidthPercent / 200);
  QRect textRect(r.left(), r.top() + 2, r.width(), fm.height());
  if (blackKeyRect(index - 1).isValid()) textRect.setLeft(r.left() + blackHalfW + 1);
  if (blackKeyRect(index + 1).isValid()) textRect.setRight(r.right() - blackHalfW - 1);
  // A key too narrow for the label gets no clipped label: the same rule the sample number follows.
  const bool fits = textRect.width() >= fm.horizontalAdvance(label);
  if (fits) {
    p.setPen(theme_.keyBlackEdge);
    p.drawText(textRect, Qt::AlignHCenter | Qt::AlignTop, label);
  }
  p.setFont(previous);
}

int KeyboardPane::keyAt(const QPoint& pos) const {
  if (!laidOut_) return -1;
  // BLACK KEYS FIRST. A click on a black key is geometrically inside the white key beneath it, so testing
  // whites first would resolve to the wrong note — and the wrong note is not a near miss, it is a
  // different pitch a semitone away.
  for (int i = 0; i < kKeyCount; ++i) {
    const int key = kFirstKey + i;
    if (!isBlackKey(key)) continue;
    if (blackRect_[i].contains(pos)) return key;
  }
  for (int i = 0; i < kKeyCount; ++i) {
    const int key = kFirstKey + i;
    if (isBlackKey(key)) continue;
    if (whiteRect_[i].contains(pos)) return key;
  }
  return -1;
}

void KeyboardPane::setSoundingKeys(const std::set<int>& keys) {
  if (sounding_ == keys) return;
  sounding_ = keys;
  update();
}

void KeyboardPane::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  laidOut_ = false;
  layoutKeys();
}

void KeyboardPane::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QWidget::mousePressEvent(event);
    return;
  }
  if (!laidOut_) layoutKeys();

  const int key = keyAt(event->position().toPoint());
  if (key < 0) return;

  // VELOCITY FROM WHERE IN THE KEY YOU PRESSED, which is the only expressive control a mouse has on a
  // keyboard: near the top is a light touch, near the bottom a hard one. The Win32 shell did this from the
  // same geometry it drew with, and so does this — but the mapping now lives in ONE function that the
  // report calls too, and the pane DRAWS it, because the previous version computed a velocity the user had
  // no way to see or identify (docs/19 item 3).
  const QRect r = keyRect(key);
  const int y = event->position().toPoint().y();
  const int velocity = velocityAtY(key, y);

  pressedKey_ = key;
  const int depthPx = r.isValid() ? std::clamp(y - r.top(), 0, r.height()) : 0;
  lastDepth_ = r.isValid() && r.height() > 0 ? static_cast<double>(depthPx) / r.height() : 0.0;
  lastVelocity_ = velocity;
  lastKey_ = key;
  pressY_ = y;
  update();
  emit keyPressed(key, velocity);
}

void KeyboardPane::mouseMoveEvent(QMouseEvent* event) {
  // A drag across the keys plays them, which is how a keyboard is actually used with a pointer rather
  // than a note at a time.
  if (pressedKey_ < 0) {
    QWidget::mouseMoveEvent(event);
    return;
  }
  const int key = keyAt(event->position().toPoint());
  if (key < 0 || key == pressedKey_) return;

  const int previous = pressedKey_;
  emit keyReleased(previous);
  pressedKey_ = key;
  // THE SAME DEPTH RULE while dragging. This emitted a flat 100 before, so a drag produced a velocity the
  // mouse could not have asked for and the drawn depth would have described a press that never happened.
  const int y = event->position().toPoint().y();
  const QRect r = keyRect(key);
  const int depthPx = r.isValid() ? std::clamp(y - r.top(), 0, r.height()) : 0;
  lastDepth_ = r.isValid() && r.height() > 0 ? static_cast<double>(depthPx) / r.height() : 0.0;
  lastVelocity_ = velocityAtY(key, y);
  lastKey_ = key;
  pressY_ = y;
  update();
  emit keyPressed(key, lastVelocity_);
}

void KeyboardPane::mouseReleaseEvent(QMouseEvent* event) {
  if (pressedKey_ >= 0) {
    emit keyReleased(pressedKey_);
    pressedKey_ = -1;
    update();
  }
  QWidget::mouseReleaseEvent(event);
}

void KeyboardPane::leaveEvent(QEvent* event) {
  if (pressedKey_ >= 0) {
    emit keyReleased(pressedKey_);
    pressedKey_ = -1;
    update();
  }
  QWidget::leaveEvent(event);
}

void KeyboardPane::paintEvent(QPaintEvent* event) {
  Q_UNUSED(event);
  if (!laidOut_) layoutKeys();

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, false);  // key edges are axis-aligned; AA would blur the gaps
  p.setRenderHint(QPainter::TextAntialiasing, true);
  p.fillRect(rect(), theme_.paneBg);

  p.setFont(theme_.uiFont(-2));

  // THE VELOCITY RULE, IN WORDS, ABOVE THE KEY BED. The user could not identify what was drawn on this pane
  // (docs/19 item 3: "I'm not sure what the green lines are"), so the rule is no longer left to be guessed
  // from a colour: this line is the catalog's own sentence for it (`keyboard.velocity`) with the velocity
  // the last press produced in it, and it sits where the eye lands before the keys rather than on top of
  // them. Kept available for debug, but hidden from the user by default.
  if (showVelocityMeter_) {
    p.setPen(theme_.textDim);
    p.drawText(QRect(kSideMargin, 0, std::max(1, width() - kSideMargin * 2), kHintHeight),
               Qt::AlignLeft | Qt::AlignVCenter,
               QString::fromStdString(akseq::loc::tr(
                   "keyboard.velocity", {{"velocity", std::to_string(lastVelocity_)}})));
  }

  // The white keys first, edge to edge, so there is never a gap between two of them.
  for (int i = 0; i < kKeyCount; ++i) {
    const int key = kFirstKey + i;
    if (isBlackKey(key)) continue;
    const QRect r = whiteRect_[i];
    if (!r.isValid()) continue;

    // The three key surfaces come from the theme: a piano key is not a control and does not follow
    // controlBg — white keys are near-white in every DAW, and it is the shadowed edge that makes a black
    // key read as raised. These were literals here; they are byte-identical tokens now.
    QColor face = theme_.keyWhite;
    if (key == pressedKey_) {
      face = theme_.keyWhiteAccent;
    } else if (sounding_.count(key) != 0) {
      face = theme_.accentHover;
    }
    p.fillRect(r, face);

    // THE SAMPLE COLOUR, as a range-aid WASH over the face and then as a BAND at the foot. The wash is 12%
    // alpha of the sample's own colour, on white keys only - a black key's surface is too dark to carry it
    // and its band already says which sample serves it. It is drawn OVER the pressed/sounding accent on
    // purpose: the accent still supplies 88% of the surface, so a sounding key still reads as sounding,
    // while a range of samples stays visible at a glance even where every key is lit.
    const QColor sampleColour = resolvedColour_[i];
    if (sampleColour.isValid()) {
      QColor tint = sampleColour;
      tint.setAlpha(kFaceTintAlpha);
      p.fillRect(r, tint);
    }
    p.setPen(theme_.keyWhiteShadow);
    p.drawRect(r.adjusted(0, 0, -1, -1));
    // The band is SOLID and sits at the foot of the key, below the number: the exact statement of the
    // sample, where a black key - which stops at kBlackHeightPercent of the bed - can never cover it.
    const QRect band = colourBandRect(r);
    if (sampleColour.isValid() && band.isValid()) p.fillRect(band, sampleColour);

    // THE SAMPLE NUMBER THIS KEY IS SERVED BY (docs/19 item 3), now at the BOTTOM of the key, and the
    // octave label on every C, which moved to the TOP when the numbers took the foot (see drawOctaveLabel).
    drawSampleNumber(p, key, r);
    drawOctaveLabel(p, key, r);
  }

  // Then the black keys OVER them — the order a real keyboard is stacked in.
  for (int i = 0; i < kKeyCount; ++i) {
    const int key = kFirstKey + i;
    if (!isBlackKey(key)) continue;
    const QRect r = blackRect_[i];
    if (!r.isValid()) continue;

    QColor face = theme_.keyBlack;
    if (key == pressedKey_) {
      face = theme_.keyBlackAccent;
    } else if (sounding_.count(key) != 0) {
      face = theme_.accent;
    }
    p.fillRect(r, face);
    p.setPen(theme_.keyBlackEdge);
    p.drawRect(r.adjusted(0, 0, -1, -1));
    // The same colour band on a black key. No face wash here: see the white pass for why.
    const QColor sampleColour = resolvedColour_[i];
    const QRect band = colourBandRect(r);
    if (sampleColour.isValid() && band.isValid()) p.fillRect(band, sampleColour);
    // A black key carries the number too, when one fits in its width. `measureNumberedKeys` has already
    // answered whether it does, so the drawing does not re-decide it with different arithmetic.
    drawSampleNumber(p, key, r);
  }

  // THE VELOCITY MARKER, LAST SO IT IS ON TOP. Everything below the line is the depth the press went to,
  // and the number is the velocity that depth produced — the same function the mouse used, so what is on
  // screen cannot disagree with what was played. It stays after the button is released (dimmer), because a
  // marker that vanishes is a marker the user cannot look at; the bright form is the live press.
  // Kept available for debug, but hidden from the user by default.
  if (showVelocityMeter_) {
    const int markedKey = pressedKey_ >= 0 ? pressedKey_ : lastKey_;
    if (markedKey >= 0 && pressY_ >= 0) {
      const QRect r = keyRect(markedKey);
      if (r.isValid()) {
        const bool live = pressedKey_ >= 0;
        const int y = std::clamp(pressY_, r.top(), r.bottom());
        QColor band = theme_.effectVelocity;
        band.setAlpha(live ? 80 : 40);
        p.fillRect(QRect(r.left(), y, r.width(), r.bottom() - y + 1), band);
        QColor line = theme_.playhead;
        line.setAlpha(live ? 255 : 130);
        p.setPen(QPen(line, 2));
        p.drawLine(r.left(), y, r.right(), y);
        QColor ink = live ? theme_.playhead : theme_.textDim;
        p.setPen(ink);
        p.setFont(theme_.uiFont(-2, true));
        if (y + 13 <= r.bottom()) {
          p.drawText(QRect(r.left(), y + 1, r.width(), 12), Qt::AlignHCenter | Qt::AlignTop,
                     QString::number(lastVelocity_));
        }
        p.setFont(theme_.uiFont(-2));
      }
    }
  }
}

}  // namespace akseq::ui
