// Musical glyphs for the Score page. See score_glyphs.h for the decision.

#include "score_glyphs.h"

#include <QFile>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QString>

#include <algorithm>
#include <array>
#include <string>

namespace akseq::ui {
namespace {

struct GlyphRow {
  akseq::view::ScoreSymbol symbol;
  char32_t codepoint;
};

// The Unicode Musical Symbols block, plus the three accidentals from the BMP (which every font has). Only the
// rows this page can actually draw are listed; a symbol with no row is geometry or a chip, and the caller
// knows because `drawMusicGlyph` returns false.
constexpr std::array<GlyphRow, 15> kGlyphs{{
    {akseq::view::ScoreSymbol::TrebleClef, 0x1D11Eu},
    {akseq::view::ScoreSymbol::BassClef, 0x1D122u},
    {akseq::view::ScoreSymbol::PercussionClef, 0x1D125u},
    {akseq::view::ScoreSymbol::RestWhole, 0x1D13Bu},
    {akseq::view::ScoreSymbol::RestHalf, 0x1D13Cu},
    {akseq::view::ScoreSymbol::RestQuarter, 0x1D13Du},
    {akseq::view::ScoreSymbol::RestEighth, 0x1D13Eu},
    {akseq::view::ScoreSymbol::RestSixteenth, 0x1D13Fu},
    {akseq::view::ScoreSymbol::RestThirtySecond, 0x1D140u},
    {akseq::view::ScoreSymbol::RestSixtyFourth, 0x1D141u},
    {akseq::view::ScoreSymbol::AccidentalSharp, 0x266Fu},
    {akseq::view::ScoreSymbol::AccidentalFlat, 0x266Du},
    {akseq::view::ScoreSymbol::AccidentalNatural, 0x266Eu},
    {akseq::view::ScoreSymbol::AccidentalDoubleSharp, 0x1D12Au},
    {akseq::view::ScoreSymbol::AccidentalDoubleFlat, 0x1D12Bu},
}};

char32_t codepointFor(akseq::view::ScoreSymbol symbol) {
  for (const GlyphRow& row : kGlyphs) {
    if (row.symbol == symbol) return row.codepoint;
  }
  return 0;
}

// The families to try, in order. "Noto Music" is bundled as a Qt resource (`:/fonts/NotoMusic-Regular.ttf`,
// SIL OFL 1.1) so every platform gets engraved Unicode Musical Symbols (U+1D100..U+1D1FF) and BMP accidentals
// (U+266D..U+266F). System music fonts ("Bravura", "Apple Symbols" on macOS, "Segoe UI Symbol" on Windows)
// follow as fallbacks when running a test binary compiled without the font resource bundle.
constexpr std::array<const char*, 8> kFamilies{{
    "Noto Music",
    "Bravura",
    "Apple Symbols",
    "Segoe UI Symbol",
    "Segoe UI Historic",
    "Arial Unicode MS",
    "DejaVu Sans",
    "Arial",
}};

void ensureMusicFontRegistered() {
  static bool registered = false;
  if (registered) return;
  registered = true;
  const QString resourcePath = QStringLiteral(":/fonts/NotoMusic-Regular.ttf");
  if (QFile::exists(resourcePath)) {
    (void)QFontDatabase::addApplicationFont(resourcePath);
  }
}

const QFont& glyphFont(char32_t codepoint, int* outFamilyIndex) {
  ensureMusicFontRegistered();
  static std::array<QFont, kFamilies.size()> fonts;
  static bool initialized = false;
  if (!initialized) {
    for (std::size_t i = 0; i < kFamilies.size(); ++i) {
      fonts[i] = QFont(QString::fromLatin1(kFamilies[i]));
      fonts[i].setPixelSize(100);
    }
    initialized = true;
  }
  for (std::size_t i = 0; i < kFamilies.size(); ++i) {
    const QFontMetricsF metrics(fonts[i]);
    if (metrics.inFontUcs4(codepoint)) {
      if (outFamilyIndex != nullptr) *outFamilyIndex = static_cast<int>(i);
      return fonts[i];
    }
  }
  if (outFamilyIndex != nullptr) *outFamilyIndex = -1;
  // No installed family claims it. Returning the bundled music font lets Qt's own fallback try; the caller's
  // `inFontUcs4` check (below) has already decided this is a best effort.
  return fonts[0];
}

}  // namespace

QString musicGlyphText(akseq::view::ScoreSymbol symbol) {
  const char32_t codepoint = codepointFor(symbol);
  if (codepoint == 0) return {};
  return QString::fromUcs4(&codepoint, 1);
}

bool drawMusicGlyph(QPainter& painter, akseq::view::ScoreSymbol symbol, const QRectF& box,
                    const QColor& colour, const QFont& fallbackFont) {
  const char32_t codepoint = codepointFor(symbol);
  if (codepoint == 0 || box.width() <= 0.0 || box.height() <= 0.0) return false;
  int family = -1;
  const QFont& font = glyphFont(codepoint, &family);
  const QFontMetricsF metrics(font);
  if (family < 0 && !metrics.inFontUcs4(codepoint)) {
    // The BMP accidentals are present in almost every font, so try the page's own face for those before giving
    // up. A missing music font must not turn a sharp into a blank.
    const QFontMetricsF fallbackMetrics(fallbackFont);
    if (!fallbackMetrics.inFontUcs4(codepoint)) return false;
    QPainterPath path;
    path.addText(0.0, 0.0, fallbackFont, musicGlyphText(symbol));
    const QRectF bounds = path.boundingRect();
    if (bounds.isEmpty()) return false;
    const double scale = std::min(box.width() / bounds.width(), box.height() / bounds.height());
    painter.save();
    painter.translate(box.center());
    painter.scale(scale, scale);
    painter.translate(-bounds.center());
    painter.fillPath(path, colour);
    painter.restore();
    return true;
  }

  QPainterPath path;
  path.addText(0.0, 0.0, font, musicGlyphText(symbol));
  const QRectF bounds = path.boundingRect();
  if (bounds.isEmpty()) return false;
  // The reference glyph is drawn at 100 px; scale it into the page's box, preserving aspect, and centre it.
  const double scale = std::min(box.width() / bounds.width(), box.height() / bounds.height());
  painter.save();
  painter.translate(box.center());
  painter.scale(scale, scale);
  painter.translate(-bounds.center());
  painter.fillPath(path, colour);
  painter.restore();
  return true;
}

}  // namespace akseq::ui
