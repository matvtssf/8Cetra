#include "icons.h"
#include "svg_icons.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <QPixmap>

#include <cmath>

namespace akseq::ui {

namespace {

// ---------------------------------------------------------------------------------------------
// THE ASSIGNED SVG FIRST, THE PAINTED GLYPH AS THE FALLBACK
// ---------------------------------------------------------------------------------------------
//
// THE USER'S REQUEST (2026-10-24): *"the other day I was assigning SVGs to icons, any chance we can
// install them?"* They spent an evening in `tools/icon_workbench` storing one replacement SVG per glyph
// (`tools/icon_workbench/svg/<icon-id>.svg`, authored with `currentColor`). Installing means the app
// renders those files instead of painting the glyph.
//
// EVERY FACTORY BELOW ASKS THIS ONE RULE, which is why it is one function rather than a copy in each:
//
//   * `svgIconAvailable(id)` is true only when THIS build embedded that id (Qt6::Svg linked and the file
//     present). The user's assignment wins, and the loader recolours the file's `currentColor` to the
//     theme colour the caller passes, so an affected icon still takes the palette.
//   * Otherwise — a glyph with no assignment, or a kit without Qt6::Svg — a null QIcon comes back and the
//     painted drawing below runs exactly as it did before the assets existed. An unassigned glyph must
//     never become an empty slot; that is the whole reason the fallback is not optional.
//   * The 2x pixmap is added so QIcon HAS a 2x representation on a scaled display. Without it a 19px rail
//     glyph is an upscaled 1x bitmap at 150% scaling, which is exactly the blur the painted glyphs avoided.
//
// `id == nullptr` means the glyph has no workbench catalog item at all, so only the painted form exists.
QIcon assignedSvgIcon(const char* id, const QColor& colour, int size) {
  if (id == nullptr || size <= 0) return {};
  const QString name = QString::fromLatin1(id);
  if (!svgIconAvailable(name)) return {};
  const QPixmap normal = svgIconPixmap(name, colour, size, 1.0);
  if (normal.isNull()) return {};
  QIcon icon(normal);
  const QPixmap hidpi = svgIconPixmap(name, colour, size, 2.0);
  if (!hidpi.isNull()) icon.addPixmap(hidpi);
  return icon;
}

// The enum -> workbench id tables, kept beside each other so a missing/renamed asset is one grep away.
// nullptr is deliberate: Tracker and Sustain have no workbench item, so they stay painted.
const char* sidebarSvgId(SidebarIcon which) {
  switch (which) {
    case SidebarIcon::SongList:    return "sidebar.song_list";
    case SidebarIcon::Info:        return "sidebar.info";
    case SidebarIcon::Instruments: return "sidebar.instruments";
    case SidebarIcon::Sequencer:   return "sidebar.sequencer";
    case SidebarIcon::Tracker:     return nullptr;  // no workbench item: painted only
    case SidebarIcon::Mml:         return "sidebar.mml";
    case SidebarIcon::Samples:     return "sidebar.samples";
    case SidebarIcon::Score:       return "sidebar.score";
    case SidebarIcon::Sustain:     return nullptr;  // no workbench item: painted only
    case SidebarIcon::Gear:        return "sidebar.gear";
  }
  return nullptr;
}

// The metronome came to the app as the user's SVG, but the workbench has no catalog id for it, so it is
// painted (ui/icons.cpp drawMetronome) and cannot be replaced through the store yet.
const char* transportSvgId(TransportIcon which) {
  switch (which) {
    case TransportIcon::RewindToStart: return "transport.rewind";
    case TransportIcon::Play:          return "transport.play";
    case TransportIcon::Pause:         return "transport.pause";
    case TransportIcon::Stop:          return "transport.stop";
    case TransportIcon::Loop:          return "transport.loop";
    case TransportIcon::Snap:          return "transport.snap";
    case TransportIcon::Reverb:        return "transport.reverb";
    case TransportIcon::Metronome:     return nullptr;  // no workbench item: painted only
  }
  return nullptr;
}

const char* fileSvgId(FileIcon which) {
  switch (which) {
    case FileIcon::New:    return "file.new";
    case FileIcon::Open:   return "file.open";
    case FileIcon::Save:   return "file.save";
    case FileIcon::Export: return "file.export";
  }
  return nullptr;
}

void drawSongs(QPainter& p, qreal s, const QColor& c) {
  // A list: three rows, each a bullet and a bar.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  const qreal dot = s * 0.11;
  const qreal x0 = s * 0.16;
  const qreal barX = s * 0.36;
  const qreal barW = s * 0.50;
  for (int i = 0; i < 3; ++i) {
    const qreal cy = s * (0.27 + 0.23 * i);
    p.drawEllipse(QPointF(x0, cy), dot, dot);
    p.drawRoundedRect(QRectF(barX, cy - s * 0.055, barW, s * 0.11), s * 0.05, s * 0.05);
  }
}

void drawInfo(QPainter& p, qreal s, const QColor& c) {
  // An info mark (circle with 'i' glyph)
  p.setPen(QPen(c, std::max<qreal>(1.2, s * 0.08), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  p.setBrush(Qt::NoBrush);
  p.drawEllipse(QRectF(s * 0.16, s * 0.16, s * 0.68, s * 0.68));

  // The dot of the 'i'
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  p.drawEllipse(QPointF(s * 0.50, s * 0.35), s * 0.065, s * 0.065);

  // The stem of the 'i'
  p.drawRoundedRect(QRectF(s * 0.44, s * 0.46, s * 0.12, s * 0.26), s * 0.04, s * 0.04);
}

void drawInstruments(QPainter& p, qreal s, const QColor& c) {
  // A piano key: a rounded body with three black keys cut in above it.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  p.drawRoundedRect(QRectF(s * 0.16, s * 0.24, s * 0.68, s * 0.52), s * 0.08, s * 0.08);
  // Cut the black keys out of the body by drawing them in the transparent colour is not available,
  // so instead the white key gaps are drawn as notches over the body using composition.
  p.setCompositionMode(QPainter::CompositionMode_Clear);
  for (int i = 0; i < 4; ++i) {
    const qreal x = s * (0.27 + 0.16 * i);
    p.drawRect(QRectF(x, s * 0.40, s * 0.045, s * 0.36));
  }
  p.setCompositionMode(QPainter::CompositionMode_SourceOver);
  // The black keys, sitting between the notches.
  p.setBrush(c);
  for (int i = 0; i < 3; ++i) {
    const qreal x = s * (0.34 + 0.16 * i);
    p.drawRect(QRectF(x, s * 0.24, s * 0.09, s * 0.22));
  }
}

void drawSequencer(QPainter& p, qreal s, const QColor& c) {
  // Note blocks on a grid — the arrangement pane's own subject.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  const qreal h = s * 0.13;
  const qreal rows[3] = {0.24, 0.44, 0.64};
  const qreal starts[3] = {0.18, 0.30, 0.22};
  const qreal lens[3] = {0.30, 0.46, 0.38};
  for (int i = 0; i < 3; ++i) {
    p.drawRoundedRect(QRectF(s * starts[i], s * rows[i], s * lens[i], h), s * 0.03, s * 0.03);
  }
  // A playhead rule down the middle, so the icon says "timeline".
  p.setBrush(c.lighter(150));
  p.drawRect(QRectF(s * 0.62, s * 0.18, s * 0.035, s * 0.64));
}

void drawTracker(QPainter& p, qreal s, const QColor& c) {
  // Amiga tracker pattern grid: vertical channel columns with discrete pattern rows.
  p.setPen(Qt::NoPen);
  const qreal colW = s * 0.18;
  const qreal cols[3] = {s * 0.16, s * 0.41, s * 0.66};
  const qreal rowH = s * 0.09;
  const qreal rows[4] = {s * 0.20, s * 0.35, s * 0.50, s * 0.65};

  for (int col = 0; col < 3; ++col) {
    for (int row = 0; row < 4; ++row) {
      if (row == 1 && col == 1) {
        p.setBrush(c.lighter(150));
      } else if (row == 2 && col != 1) {
        p.setBrush(c);
      } else {
        QColor dim = c;
        dim.setAlpha(120);
        p.setBrush(dim);
      }
      p.drawRoundedRect(QRectF(cols[col], rows[row], colW, rowH), s * 0.02, s * 0.02);
    }
  }
  // Subtle cursor line across row 1
  p.setBrush(c);
  p.drawRect(QRectF(s * 0.10, s * 0.44, s * 0.80, s * 0.025));
}

void drawMml(QPainter& p, qreal s, const QColor& c) {
  // A text cursor in a line of text: three faint rules and one bright caret.
  p.setPen(Qt::NoPen);
  QColor faint = c;
  faint.setAlpha(110);
  p.setBrush(faint);
  for (int i = 0; i < 3; ++i) {
    const qreal y = s * (0.28 + 0.20 * i);
    p.drawRect(QRectF(s * 0.16, y, s * (i == 1 ? 0.34 : 0.56), s * 0.085));
  }
  // The caret, at the end of the middle line.
  p.setBrush(c);
  p.drawRoundedRect(QRectF(s * 0.58, s * 0.44, s * 0.10, s * 0.30), s * 0.03, s * 0.03);
}

void drawSamples(QPainter& p, qreal s, const QColor& c) {
  // A waveform: a centre line with symmetric bars, tallest in the middle.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  const int bars = 7;
  const qreal w = s * 0.075;
  const qreal gap = (s * 0.68 - bars * w) / (bars - 1);
  const qreal cx = s * 0.16;
  const qreal mid = s * 0.50;
  for (int i = 0; i < bars; ++i) {
    // A smooth envelope so the silhouette reads as audio rather than as a bar chart.
    const qreal t = static_cast<qreal>(i) / (bars - 1);
    const qreal envelope = 0.28 + 0.72 * std::sin(t * M_PI);
    const qreal h = s * 0.60 * envelope * 0.5;
    p.drawRoundedRect(QRectF(cx + i * (w + gap), mid - h, w, h * 2.0), w * 0.45, w * 0.45);
  }
}

void drawRewindToStart(QPainter& p, qreal s, const QColor& c) {
  // A vertical rule with one chevron pointing into it. Different at a glance from Rewind (three chevrons,
  // added later if a step-back is wanted), and it reads as "to the beginning" rather than "back a bit".
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  p.drawRoundedRect(QRectF(s * 0.18, s * 0.24, s * 0.10, s * 0.52), s * 0.04, s * 0.04);
  QPainterPath chevron;
  chevron.moveTo(s * 0.80, s * 0.22);
  chevron.lineTo(s * 0.80, s * 0.78);
  chevron.lineTo(s * 0.36, s * 0.50);
  chevron.closeSubpath();
  p.drawPath(chevron);
}

void drawPlay(QPainter& p, qreal s, const QColor& c) {
  // The triangle everyone already knows. Rounded corners so it belongs to the same family as the rest.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  QPainterPath tri;
  tri.moveTo(s * 0.26, s * 0.18);
  tri.lineTo(s * 0.82, s * 0.50);
  tri.lineTo(s * 0.26, s * 0.82);
  tri.closeSubpath();
  p.drawPath(tri);
}

void drawPause(QPainter& p, qreal s, const QColor& c) {
  // ONE WIDE BAR WITH A NOTCH CUT FROM EACH SIDE, not two bars. The notch is taken with
  // CompositionMode_Clear so the gap is genuinely transparent rather than drawn in a background colour — the
  // icon sits on whatever surface the theme gives the button, and a painted gap would be a rectangle of the
  // wrong colour the moment the button is hovered.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  p.drawRoundedRect(QRectF(s * 0.24, s * 0.18, s * 0.52, s * 0.64), s * 0.08, s * 0.08);
  p.setCompositionMode(QPainter::CompositionMode_Clear);
  p.drawRect(QRectF(s * 0.44, s * 0.18, s * 0.12, s * 0.64));
  p.setCompositionMode(QPainter::CompositionMode_SourceOver);
}

void drawStop(QPainter& p, qreal s, const QColor& c) {
  // A ROUNDED SQUARE. Square because a circle is a RECORD button — the one confusion a stop control must not
  // create — and rounded so it is visibly the same family as the other glyphs.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  p.drawRoundedRect(QRectF(s * 0.24, s * 0.24, s * 0.52, s * 0.52), s * 0.10, s * 0.10);
}

void drawLoop(QPainter& p, qreal s, const QColor& c, bool on) {
  // A closed circuit with an arrowhead: the shape says "this repeats". Engaged draws SOLID and disengaged
  // draws as an outline, so the state reads without a second colour — the theme has one accent and spending
  // it here would make the transport compete with the playhead.
  QPen pen(c, std::max(1.4, s * 0.11));
  pen.setCapStyle(Qt::RoundCap);
  pen.setJoinStyle(Qt::RoundJoin);
  p.setPen(pen);
  p.setBrush(Qt::NoBrush);
  const QRectF r(s * 0.20, s * 0.26, s * 0.60, s * 0.48);
  p.drawArc(r, 40 * 16, 280 * 16);
  p.setPen(Qt::NoPen);
  if (on) {
    p.setBrush(c);
    QPainterPath head;
    head.moveTo(s * 0.60, s * 0.14);
    head.lineTo(s * 0.86, s * 0.30);
    head.lineTo(s * 0.56, s * 0.40);
    head.closeSubpath();
    p.drawPath(head);
  }
}

void drawSnap(QPainter& p, qreal s, const QColor& c, bool on) {
  // A ruler tick with a bar beside it: snapping is "land on the marks". The bar is thicker when engaged.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  p.drawRect(QRectF(s * 0.16, s * 0.60, s * 0.68, on ? s * 0.16 : s * 0.09));
  for (int i = 0; i < 3; ++i) {
    const qreal x = s * (0.20 + 0.26 * i);
    p.drawRect(QRectF(x, s * 0.26, s * 0.07, s * 0.26));
  }
}

void drawMetronome(QPainter& p, qreal s, const QColor& c, bool on) {
  // A METRONOME, from the SVG the user supplied: a body that tapers from a wide base to a narrow crown, a pendulum arm
  // leaning out of it and a scale on the face. Engaged (`on`) the body is filled and the arm swings the other way, which
  // is what makes the button read as running rather than merely present — the same trick Loop and Snap use.
  const QColor ink = c;
  p.setRenderHint(QPainter::Antialiasing, true);

  // THE BODY: a trapezoid, narrow at the top, on a wider foot.
  QPolygonF body;
  body << QPointF(s * 0.36, s * 0.14) << QPointF(s * 0.64, s * 0.14) << QPointF(s * 0.78, s * 0.80)
       << QPointF(s * 0.22, s * 0.80);
  QPen outline(ink, std::max<qreal>(1.2, s * 0.10));
  outline.setJoinStyle(Qt::RoundJoin);
  p.setPen(outline);
  p.setBrush(on ? QBrush(ink) : Qt::NoBrush);
  p.drawPolygon(body);

  // THE FOOT: a bar under the body, so the glyph sits on something.
  p.setPen(Qt::NoPen);
  p.setBrush(ink);
  p.drawRect(QRectF(s * 0.16, s * 0.82, s * 0.68, s * 0.10));

  // THE SCALE, on the face: three ticks down the left of the body. Drawn in the BACKGROUND colour when the body is
  // filled, or they would be invisible against it.
  const QColor tickInk = on ? QColor(0, 0, 0, 110) : ink;
  p.setPen(QPen(tickInk, std::max<qreal>(1.0, s * 0.06)));
  for (int i = 0; i < 3; ++i) {
    const qreal y = s * (0.30 + 0.16 * i);
    p.drawLine(QPointF(s * 0.36, y), QPointF(s * 0.48, y));
  }

  // THE PENDULUM ARM: from the crown's pivot out of the body, leaning right when idle and left when engaged.
  QPen arm(ink, std::max<qreal>(1.4, s * 0.10));
  arm.setCapStyle(Qt::RoundCap);
  p.setPen(arm);
  const QPointF pivot(s * 0.50, s * 0.22);
  const QPointF tip = on ? QPointF(s * 0.30, s * 0.66) : QPointF(s * 0.70, s * 0.62);
  p.drawLine(pivot, tip);
  // THE WEIGHT on the arm, a small blob, so the arm is not a bare line.
  p.setPen(Qt::NoPen);
  p.setBrush(ink);
  const QPointF weight = pivot + (tip - pivot) * 0.62;
  p.drawEllipse(weight, s * 0.075, s * 0.075);
}

void drawReverb(QPainter& p, qreal s, const QColor& c, bool on) {
  Q_UNUSED(on);
  // Reverb / reflection waves: sound source dot at bottom-left and 3 expanding reflection arcs
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  const qreal cx = s * 0.28;
  const qreal cy = s * 0.72;
  p.drawEllipse(QPointF(cx, cy), s * 0.09, s * 0.09);

  for (int i = 1; i <= 3; ++i) {
    const qreal r = s * (0.16 + 0.16 * i);
    QPen pen(c, std::max(1.2, s * (0.11 - 0.015 * i)));
    pen.setCapStyle(Qt::RoundCap);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    const QRectF arcRect(cx - r, cy - r, r * 2.0, r * 2.0);
    p.drawArc(arcRect, 10 * 16, 70 * 16);
  }
}

// ---------------------------------------------------------------------------------------------
// The File pane's glyphs
// ---------------------------------------------------------------------------------------------
//
// A FOLDED PAGE IS THE CONSTANT across all four, so they read as one family: New is the blank page, Open has an
// arrow entering it, Save has a bar across its foot, Export has an arrow leaving. Without the shared outline these
// are four unrelated pictures that happen to sit together.
//
// The page is drawn as a PATH with its top-right corner cut, rather than a rectangle plus a separate triangle:
// one outline means one pen stroke, so there is no seam where the fold meets the page.

// The page outline, inset so the arrows and bars below have room around it.
QPainterPath pagePath(qreal s) {
  const qreal left = s * 0.24;
  const qreal right = s * 0.76;
  const qreal top = s * 0.14;
  const qreal bottom = s * 0.86;
  const qreal fold = s * 0.16;
  QPainterPath path;
  path.moveTo(left, top);
  path.lineTo(right - fold, top);  // across the top, stopping short of the fold
  path.lineTo(right, top + fold);  // the diagonal cut
  path.lineTo(right, bottom);
  path.lineTo(left, bottom);
  path.closeSubpath();
  return path;
}

// A short arrowhead on a horizontal line: entering (pointing right, from the left edge) or leaving. Used by Open
// and Export, which are the same drawing mirrored — one direction is the whole difference between them, and
// deriving one from the other is what keeps them a matched pair rather than two drawings that drifted apart.
void drawFileArrow(QPainter& p, qreal s, const QColor& c, bool entering) {
  const qreal midY = s * 0.52;
  const qreal tailX = entering ? s * 0.06 : s * 0.94;
  const qreal headX = entering ? s * 0.34 : s * 0.66;
  p.setPen(QPen(c, std::max<qreal>(1.2, s * 0.09), Qt::SolidLine, Qt::RoundCap));
  p.drawLine(QPointF(tailX, midY), QPointF(headX, midY));
  const qreal back = entering ? -1.0 : 1.0;
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  QPainterPath head;
  head.moveTo(headX, midY);
  head.lineTo(headX + back * s * 0.12, midY - s * 0.11);
  head.lineTo(headX + back * s * 0.12, midY + s * 0.11);
  head.closeSubpath();
  p.drawPath(head);
}

void drawFileIcon(QPainter& p, qreal s, const QColor& c, FileIcon which) {
  p.setBrush(Qt::NoBrush);
  p.setPen(QPen(c, std::max<qreal>(1.2, s * 0.08), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  p.drawPath(pagePath(s));
  switch (which) {
    case FileIcon::New:
      // Nothing inside: the blank page IS the glyph. Adding a mark would make it the same kind of thing as the
      // other three.
      break;
    case FileIcon::Open:
      drawFileArrow(p, s, c, /*entering=*/true);
      break;
    case FileIcon::Save:
      // A bar across the foot of the page, which is where a title or toolbar sits on a saved document. Filled, so
      // it reads at 16px where a thin outline would close up.
      p.setPen(Qt::NoPen);
      p.setBrush(c);
      p.drawRect(QRectF(s * 0.34, s * 0.66, s * 0.32, s * 0.12));
      break;
    case FileIcon::Export:
      drawFileArrow(p, s, c, /*entering=*/false);
      break;
  }
}

void drawGear(QPainter& p, qreal s, const QColor& c) {
  // A GEAR: eight teeth around a ring, and a hollow centre. Drawn as a polygon rather than as a font
  // glyph so it takes the theme's colour and stays sharp at any size, the same rule as every other
  // icon in this file.
  const QPointF centre(s * 0.5, s * 0.5);
  const qreal outer = s * 0.46;
  const qreal inner = s * 0.34;
  const int teeth = 8;
  const qreal step = 2.0 * 3.14159265358979323846 / teeth;
  QPainterPath path;
  for (int i = 0; i < teeth; ++i) {
    const qreal a0 = i * step;
    // Each tooth occupies a little under half the step, so the gaps read as gaps.
    const qreal aTooth0 = a0 - step * 0.20;
    const qreal aTooth1 = a0 + step * 0.20;
    const QPointF p1(centre.x() + std::cos(aTooth0) * inner, centre.y() + std::sin(aTooth0) * inner);
    const QPointF p2(centre.x() + std::cos(aTooth0) * outer, centre.y() + std::sin(aTooth0) * outer);
    const QPointF p3(centre.x() + std::cos(aTooth1) * outer, centre.y() + std::sin(aTooth1) * outer);
    const QPointF p4(centre.x() + std::cos(aTooth1) * inner, centre.y() + std::sin(aTooth1) * inner);
    if (i == 0) {
      path.moveTo(p1);
    } else {
      path.lineTo(p1);
    }
    path.lineTo(p2);
    path.lineTo(p3);
    path.lineTo(p4);
    // The gap between this tooth and the next is an arc along the inner radius.
    const qreal aNext = (i + 1) * step - step * 0.20;
    path.arcTo(QRectF(centre.x() - inner, centre.y() - inner, inner * 2, inner * 2),
               -aTooth1 * 180.0 / 3.14159265358979323846,
               -(aNext - aTooth1) * 180.0 / 3.14159265358979323846);
  }
  path.closeSubpath();
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  p.drawPath(path);

  // The bore. Cleared rather than filled with the background, so the icon works on any surface.
  p.setCompositionMode(QPainter::CompositionMode_Clear);
  p.setBrush(Qt::black);
  p.drawEllipse(centre, s * 0.135, s * 0.135);
  p.setCompositionMode(QPainter::CompositionMode_SourceOver);
}


void drawScore(QPainter& p, qreal s, const QColor& c) {
  // FIVE STAFF LINES AND A NOTE. A sheet-music glyph has to read at 21px next to a piano roll; staff lines plus
  // one filled notehead with a stem is the smallest shape that cannot be mistaken for the sequencer's blocks.
  QPen pen(c);
  pen.setWidthF(std::max<qreal>(1.0, s * 0.055));
  p.setPen(pen);
  for (int line = 0; line < 5; ++line) {
    const qreal y = s * 0.28 + line * s * 0.10;
    p.drawLine(QPointF(s * 0.12, y), QPointF(s * 0.88, y));
  }
  // The notehead on the second line from the top, with a stem rising from its right.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  p.drawEllipse(QPointF(s * 0.46, s * 0.38), s * 0.075, s * 0.055);
  pen.setWidthF(std::max<qreal>(1.2, s * 0.07));
  p.setPen(pen);
  p.drawLine(QPointF(s * 0.525, s * 0.38), QPointF(s * 0.525, s * 0.14));
}

void drawSustain(QPainter& p, qreal s, const QColor& c) {
  // A PIANO SUSTAIN PEDAL: the pedal plate at the foot, its hinge stem rising to a small cap. Drawn as
  // shapes rather than a font glyph for the same reason as every other icon here - theme colour, sharp at
  // any size.
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  // The pedal plate: a wide rounded bar along the foot of the glyph.
  p.drawRoundedRect(QRectF(s * 0.16, s * 0.70, s * 0.68, s * 0.16), s * 0.05, s * 0.05);
  // The hinge stem and its cap.
  p.drawRect(QRectF(s * 0.46, s * 0.34, s * 0.08, s * 0.36));
  p.drawRoundedRect(QRectF(s * 0.32, s * 0.24, s * 0.36, s * 0.12), s * 0.04, s * 0.04);
  // Two short toe marks on the plate, so it reads as a pedal rather than a bar.
  p.setBrush(Qt::NoBrush);
  QPen pen(c);
  pen.setWidthF(s * 0.05);
  p.setPen(pen);
  p.drawLine(QPointF(s * 0.30, s * 0.78), QPointF(s * 0.30, s * 0.80));
  p.drawLine(QPointF(s * 0.70, s * 0.78), QPointF(s * 0.70, s * 0.80));
}

}  // namespace

QIcon sidebarIcon(SidebarIcon which, const QColor& colour, int size) {
  // THE USER'S ASSIGNMENT WINS. A glyph with no stored SVG falls through to the painted switch below.
  if (const QIcon assigned = assignedSvgIcon(sidebarSvgId(which), colour, size); !assigned.isNull()) {
    return assigned;
  }
  const qreal s = size;
  QPixmap pm(static_cast<int>(s), static_cast<int>(s));
  pm.fill(Qt::transparent);

  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing, true);
  switch (which) {
    case SidebarIcon::SongList:    drawSongs(p, s, colour); break;
    case SidebarIcon::Info:        drawInfo(p, s, colour); break;
    case SidebarIcon::Instruments: drawInstruments(p, s, colour); break;
    case SidebarIcon::Sequencer:   drawSequencer(p, s, colour); break;
    case SidebarIcon::Tracker:     drawTracker(p, s, colour); break;
    case SidebarIcon::Mml:         drawMml(p, s, colour); break;
    case SidebarIcon::Samples:     drawSamples(p, s, colour); break;
    case SidebarIcon::Score:       drawScore(p, s, colour); break;
    case SidebarIcon::Sustain:     drawSustain(p, s, colour); break;
    case SidebarIcon::Gear:        drawGear(p, s, colour); break;
  }
  p.end();

  return QIcon(pm);
}

QIcon transportIcon(TransportIcon which, const QColor& colour, int size, bool on) {
  // THE USER'S ASSIGNMENT WINS. The assigned SVG cannot show the `on` state the painted Loop/Snap do; the
  // state is still readable from the colour the caller passes (engaged = the accent colour), and the painted
  // form remains the fallback for the unassigned ids (Metronome, and Pause/Loop/Snap until assigned).
  if (const QIcon assigned = assignedSvgIcon(transportSvgId(which), colour, size); !assigned.isNull()) {
    return assigned;
  }
  // DRAWN AT EXACTLY `size`, WITH NO DEVICE PIXEL RATIO ON THE PIXMAP — and that is the fix for a bug the user
  // caught on sight: "the transport buttons have the top left quadrant of the icon in it and that's all."
  //
  // The first version did BOTH halves of HiDPI handling and they cancelled out into a quarter icon:
  //
  //   constexpr qreal kDpr = 2.0;
  //   QPixmap pm(size * kDpr, size * kDpr);   // 36 physical pixels
  //   pm.setDevicePixelRatio(kDpr);           // ...declared to be 18 logical pixels
  //   p.scale(kDpr, kDpr);                    // ...and then drawn into at 2x logical scale
  //
  // Setting the ratio already makes Qt treat the 36px pixmap as an 18px image, so scaling the painter on top
  // of it draws an 18px glyph across a 36px image — whose top-left quadrant is then what a 18x18 icon slot
  // shows. Double-applying a transform is the whole failure, and it looks like a clipped icon rather than
  // like a scale error, which is why it needed a screenshot to catch.
  //
  // `QIcon` scales a QPixmap to the requested slot itself, and Qt picks the high-DPI representation when the
  // screen asks for one, so an explicit ratio is not needed and `sidebarIcon` above does without it.
  QPixmap pm(size, size);
  pm.fill(Qt::transparent);

  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing, true);
  const qreal s = size;
  switch (which) {
    case TransportIcon::RewindToStart: drawRewindToStart(p, s, colour); break;
    case TransportIcon::Play:          drawPlay(p, s, colour); break;
    case TransportIcon::Pause:         drawPause(p, s, colour); break;
    case TransportIcon::Stop:          drawStop(p, s, colour); break;
    case TransportIcon::Loop:          drawLoop(p, s, colour, on); break;
    case TransportIcon::Snap:          drawSnap(p, s, colour, on); break;
    case TransportIcon::Reverb:        drawReverb(p, s, colour, on); break;
    case TransportIcon::Metronome:     drawMetronome(p, s, colour, on); break;
  }
  p.end();

  return QIcon(pm);
}

void drawChip(QPainter& p, qreal s, const QColor& c) {
  // A square chip package with pin lines extending from each edge.
  const qreal pad = s * 0.22;
  const QRectF body(pad, pad, s - pad * 2.0, s - pad * 2.0);
  p.setPen(Qt::NoPen);
  p.setBrush(c);
  p.drawRoundedRect(body, 1.0, 1.0);

  p.setPen(QPen(c, std::max<qreal>(1.0, s * 0.09), Qt::SolidLine, Qt::FlatCap));
  const qreal p1 = s * 0.36;
  const qreal p2 = s * 0.64;

  // Top pins
  p.drawLine(QPointF(p1, 0.0), QPointF(p1, pad));
  p.drawLine(QPointF(p2, 0.0), QPointF(p2, pad));

  // Bottom pins
  p.drawLine(QPointF(p1, s - pad), QPointF(p1, s));
  p.drawLine(QPointF(p2, s - pad), QPointF(p2, s));

  // Left pins
  p.drawLine(QPointF(0.0, p1), QPointF(pad, p1));
  p.drawLine(QPointF(0.0, p2), QPointF(pad, p2));

  // Right pins
  p.drawLine(QPointF(s - pad, p1), QPointF(s, p1));
  p.drawLine(QPointF(s - pad, p2), QPointF(s, p2));
}

QIcon fileIcon(FileIcon which, const QColor& colour, int size) {
  // THE USER'S ASSIGNMENT WINS; otherwise the painted folded-page family below, unchanged.
  if (const QIcon assigned = assignedSvgIcon(fileSvgId(which), colour, size); !assigned.isNull()) {
    return assigned;
  }
  // Drawn at exactly `size` with no device-pixel-ratio, for the reason recorded at length on `transportIcon`
  // above: setting the ratio AND scaling the painter cancels into a quarter-size glyph. One rule, applied again
  // rather than rediscovered.
  QPixmap pm(size, size);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing, true);
  drawFileIcon(p, size, colour, which);
  p.end();
  return QIcon(pm);
}

QIcon chipIcon(const QColor& colour, int size) {
  // The ARAM pane's opcode readout: the user's assigned `chip` SVG when present, the painted IC otherwise.
  if (const QIcon assigned = assignedSvgIcon("chip", colour, size); !assigned.isNull()) {
    return assigned;
  }
  QPixmap pm(size, size);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing, true);
  drawChip(p, size, colour);
  p.end();
  return QIcon(pm);
}

}  // namespace akseq::ui
