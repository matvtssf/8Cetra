// Musical glyphs for the Score page (docs/149).
//
// WHY A FONT AND NOT PAINTED PATHS. The page needs clefs, rests, accidentals and a metronome mark. Drawing a
// treble clef by hand is possible but a page of hand-drawn glyphs reads as "not quite sheet music", and the
// alternative - a 1.4 MB SMuFL binary in the repository - is what the icon policy deliberately avoids. The
// system's own music font (Segoe UI Symbol on Windows) carries the Unicode Musical Symbols block, so the glyph
// is real type at any size, in the Theme's colour, with no asset to ship. If the font is ever absent the
// caller paints a fallback shape and the page is still readable - no glyph is allowed to leave a blank space.
//
// Ties, slurs, beams, stems, ledger lines and hairpins are GEOMETRY, not glyphs: they are computed from the
// layout, so they must bend and meet at the noteheads the layout placed.

#pragma once

#include "akseq/view/score.h"

#include <QColor>
#include <QFont>
#include <QRectF>
#include <QString>

class QPainter;

namespace akseq::ui {

// Draw one symbol centred in `box`, preserving its aspect ratio, in `colour`. Returns false when the symbol is
// not a type glyph (a tie, a dynamic word, a custom production chip) or when no installed font has it - the
// caller must then draw its own fallback.
[[nodiscard]] bool drawMusicGlyph(QPainter& painter, akseq::view::ScoreSymbol symbol, const QRectF& box,
                                  const QColor& colour, const QFont& fallbackFont);

// The codepoint's text, or an empty string for a symbol that is not a font glyph. Exposed so a test or a
// diagnostic can say which symbols rely on the font.
[[nodiscard]] QString musicGlyphText(akseq::view::ScoreSymbol symbol);

}  // namespace akseq::ui
