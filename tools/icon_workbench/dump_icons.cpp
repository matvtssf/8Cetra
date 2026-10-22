// dump_icons.cpp — render every glyph 8Cetra draws in code to PNG references.
//
// The sidebar/transport/file/chip icons come from the REAL product code: ui/icons.cpp is compiled into
// this tool and called through its public functions, so the references cannot drift from the app. The
// piano-roll tool buttons, the three custom cursors and the text window glyphs are drawn inline inside
// ui/piano_roll_view.cpp and ui/shell.cpp, so their geometry is COPIED here verbatim (each block names
// the lines it copies); if those change, re-run this tool after re-checking the copies.
//
// Each glyph is written twice: <id>.png at its exact in-app pixel size, and <id>@8x.png rendered at
// eight times that size through the same vector drawing (not an upscale), for inspection.
//
// Usage:  icon_dump <output-dir>
// Run with:  icon_dump.exe reference -platform offscreen   (Qt bin on PATH)

#include "icons.h"

#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPolygonF>
#include <QDir>
#include <QFont>
#include <functional>
#include <cstdio>

using akseq::ui::chipIcon;
using akseq::ui::fileIcon;
using akseq::ui::FileIcon;
using akseq::ui::sidebarIcon;
using akseq::ui::SidebarIcon;
using akseq::ui::transportIcon;
using akseq::ui::TransportIcon;

namespace {

// Theme::dark() values, from ui/theme.cpp — the colours the shell passes at each call site.
const QColor kTextPrimary{226, 232, 242};
const QColor kTextDim{150, 161, 180};
const QColor kTextFaint{96, 106, 126};
const QColor kAccent{88, 148, 232};
const QColor kAccentHover{116, 174, 250};
const QColor kSoloed{226, 176, 96};
const QColor kControlBg{42, 49, 63};
const QColor kTransportPlay{46, 184, 92};
const QColor kTransportStop{88, 148, 232};
const QColor kTransportReverb{230, 138, 46};

using DrawFn = std::function<void(QPainter&, qreal s)>;

int g_saved = 0;

void saveImages(const QString& dir, const QString& id, const QImage& atOneX, const QImage& atEightX) {
  atOneX.save(QString("%1/%2.png").arg(dir, id), "PNG");
  atEightX.save(QString("%1/%2@8x.png").arg(dir, id), "PNG");
  ++g_saved;
}

// Icons that live in ui/icons.cpp: render through the product functions at 1x and 8x.
void dumpFromIcon(const QString& dir, const QString& id, int size,
                  const std::function<QIcon(int)>& make) {
  const QImage one = make(size).pixmap(size, size).toImage();
  const int big = size * 8;
  const QImage eight = make(big).pixmap(big, big).toImage();
  saveImages(dir, id, one, eight);
}

// Glyphs whose drawing is copied here (cursors, tool buttons, text glyphs): render the same absolute
// coordinates, and derive the 8x from a transform, so the geometry is identical at both sizes.
void dumpFromDraw(const QString& dir, const QString& id, int logical, const DrawFn& draw) {
  QImage one(logical, logical, QImage::Format_ARGB32_Premultiplied);
  one.fill(Qt::transparent);
  {
    QPainter p(&one);
    p.setRenderHint(QPainter::Antialiasing, true);
    draw(p, logical);
  }
  QImage eight(logical * 8, logical * 8, QImage::Format_ARGB32_Premultiplied);
  eight.fill(Qt::transparent);
  {
    QPainter p(&eight);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.scale(8, 8);
    draw(p, logical);
  }
  saveImages(dir, id, one, eight);
}

// A single text character, centred — the window controls and the zoom +/- marks are glyphs from the
// UI font, not drawings.
void dumpTextGlyph(const QString& dir, const QString& id, const QString& text, int box, int fontPx,
                   const QColor& colour) {
  dumpFromDraw(dir, id, box, [&](QPainter& p, qreal) {
    QFont f = p.font();
    f.setPixelSize(fontPx);
    p.setFont(f);
    p.setPen(colour);
    p.drawText(QRectF(0, 0, box, box), Qt::AlignCenter, text);
  });
}

// ---- The piano-roll tool buttons — copied verbatim from ui/piano_roll_view.cpp:150-200 -------------
// (ToolPopupWidget::makeToolBtn; 32px pixmap shown at 28px). The four draw into a 32x32 pixmap.

void drawToolPencil(QPainter& p, qreal) {
  p.setBrush(QColor(245, 195, 35));
  p.setPen(Qt::black);
  QPolygonF b;
  b << QPointF(10, 6) << QPointF(22, 18) << QPointF(18, 22) << QPointF(6, 10);
  p.drawPolygon(b);
  p.setBrush(Qt::black);
  QPolygonF tip;
  tip << QPointF(3, 7) << QPointF(7, 3) << QPointF(2, 2);
  p.drawPolygon(tip);
}

void drawToolSelect(QPainter& p, qreal) {
  QPolygonF arr;
  arr << QPointF(8, 6) << QPointF(8, 24) << QPointF(14, 19) << QPointF(22, 19);
  p.setPen(QPen(Qt::white, 1.5));
  p.setBrush(kAccent);
  p.drawPolygon(arr);
}

void drawToolMove(QPainter& p, qreal) {
  p.setPen(QPen(kAccentHover, 2.5, Qt::SolidLine, Qt::RoundCap));
  p.drawLine(16, 6, 16, 26);
  p.drawLine(6, 16, 26, 16);
  p.setPen(QPen(Qt::white, 1.2));
  p.drawLine(16, 6, 16, 26);
  p.drawLine(6, 16, 26, 16);
}

void drawToolDelete(QPainter& p, qreal) {
  p.setPen(QPen(QColor(235, 75, 90), 2.0));
  p.setBrush(QColor(235, 75, 90, 80));
  p.drawRoundedRect(QRectF(8, 10, 16, 16), 3, 3);
  p.drawLine(6, 10, 26, 10);
  p.drawLine(12, 6, 20, 6);
}

// ---- The custom cursors — copied verbatim from ui/piano_roll_view.cpp:42-128 -----------------------
// makeScissorsCursor / makePencilCursor / makeStopSignCursor; 24x24 pixmaps, hotspot noted in the
// workbench catalog.

void drawCursorScissors(QPainter& p, qreal) {
  p.setPen(QPen(Qt::black, 2.8, Qt::SolidLine, Qt::RoundCap));
  p.drawLine(QPointF(2, 2), QPointF(15, 15));
  p.drawLine(QPointF(2, 14), QPointF(15, 3));
  p.setPen(QPen(Qt::white, 1.4, Qt::SolidLine, Qt::RoundCap));
  p.drawLine(QPointF(2, 2), QPointF(14, 14));
  p.drawLine(QPointF(2, 14), QPointF(14, 2));
  p.setPen(QPen(Qt::black, 2.2));
  p.setBrush(Qt::NoBrush);
  p.drawEllipse(QRectF(13, 13, 8, 8));
  p.drawEllipse(QRectF(13, 1, 8, 8));
  p.setPen(QPen(QColor(220, 220, 220), 1.2));
  p.drawEllipse(QRectF(13, 13, 8, 8));
  p.drawEllipse(QRectF(13, 1, 8, 8));
  p.setPen(Qt::black);
  p.setBrush(QColor(255, 200, 50));
  p.drawEllipse(QRectF(6.5, 6.5, 3.5, 3.5));
}

void drawCursorPencil(QPainter& p, qreal) {
  QPolygonF tip;
  tip << QPointF(0, 0) << QPointF(6, 1) << QPointF(1, 6);
  p.setPen(Qt::NoPen);
  p.setBrush(QColor(25, 25, 25));
  p.drawPolygon(tip);
  QPolygonF wood;
  wood << QPointF(6, 1) << QPointF(10, 5) << QPointF(5, 10) << QPointF(1, 6);
  p.setBrush(QColor(225, 185, 135));
  p.drawPolygon(wood);
  QPolygonF body;
  body << QPointF(10, 5) << QPointF(18, 13) << QPointF(13, 18) << QPointF(5, 10);
  p.setBrush(QColor(245, 195, 35));
  p.setPen(QPen(QColor(50, 40, 10), 1.0));
  p.drawPolygon(body);
  QPolygonF ferrule;
  ferrule << QPointF(18, 13) << QPointF(20, 15) << QPointF(15, 20) << QPointF(13, 18);
  p.setBrush(QColor(180, 185, 190));
  p.setPen(QPen(QColor(70, 75, 80), 0.8));
  p.drawPolygon(ferrule);
  QPolygonF eraser;
  eraser << QPointF(20, 15) << QPointF(23, 18) << QPointF(18, 23) << QPointF(15, 20);
  p.setBrush(QColor(240, 110, 130));
  p.setPen(QPen(QColor(80, 20, 30), 1.0));
  p.drawPolygon(eraser);
}

void drawCursorStopSign(QPainter& p, qreal) {
  p.setPen(QPen(QColor(220, 45, 45), 2.5));
  p.setBrush(QColor(220, 45, 45, 40));
  p.drawEllipse(QRectF(3, 3, 18, 18));
  p.setPen(QPen(QColor(220, 45, 45), 2.5, Qt::SolidLine, Qt::RoundCap));
  p.drawLine(QPointF(6.5, 6.5), QPointF(17.5, 17.5));
}

}  // namespace

int main(int argc, char** argv) {
  QGuiApplication app(argc, argv);
  if (argc < 2) {
    std::fprintf(stderr, "usage: icon_dump <output-dir>\n");
    return 2;
  }
  const QString dir = argv[1];
  QDir().mkpath(dir);

  // Sidebar rail (ui/icons.cpp, 18px in the rail; the gear pinned at shell.cpp:676).
  const struct { SidebarIcon icon; const char* name; } sidebar[] = {
      {SidebarIcon::SongList, "song_list"}, {SidebarIcon::Info, "info"},
      {SidebarIcon::Instruments, "instruments"}, {SidebarIcon::Sequencer, "sequencer"},
      {SidebarIcon::Mml, "mml"}, {SidebarIcon::Samples, "samples"},
      {SidebarIcon::Gear, "gear"},
  };
  for (const auto& e : sidebar) {
    dumpFromIcon(dir, QString("sidebar.%1.dim").arg(e.name), 18,
                 [&](int s) { return sidebarIcon(e.icon, kTextDim, s); });
    dumpFromIcon(dir, QString("sidebar.%1.active").arg(e.name), 18,
                 [&](int s) { return sidebarIcon(e.icon, kAccentHover, s); });
    }
  // The ARAM pane reuses the samples glyph small and in the accent colour (aram_pane.cpp:126).
  dumpFromIcon(dir, "sidebar.samples.accent12", 12,
               [&](int s) { return sidebarIcon(SidebarIcon::Samples, kAccent, s); });

  // Transport (ui/icons.cpp, drawn at up to 18px inside the transport buttons).
  dumpFromIcon(dir, "transport.rewind", 18,
               [&](int s) { return transportIcon(TransportIcon::RewindToStart, kTextPrimary, s); });
  dumpFromIcon(dir, "transport.play", 18,
               [&](int s) { return transportIcon(TransportIcon::Play, kTransportPlay, s); });
  dumpFromIcon(dir, "transport.pause", 18,
               [&](int s) { return transportIcon(TransportIcon::Pause, kTransportPlay, s); });
  dumpFromIcon(dir, "transport.stop", 18,
               [&](int s) { return transportIcon(TransportIcon::Stop, kTransportStop, s); });
  dumpFromIcon(dir, "transport.loop.on", 18,
               [&](int s) { return transportIcon(TransportIcon::Loop, kTransportPlay, s, true); });
  dumpFromIcon(dir, "transport.loop.off", 18,
               [&](int s) { return transportIcon(TransportIcon::Loop, kTransportPlay, s, false); });
  dumpFromIcon(dir, "transport.snap.on", 18,
               [&](int s) { return transportIcon(TransportIcon::Snap, kTextPrimary, s, true); });
  dumpFromIcon(dir, "transport.snap.off", 18,
               [&](int s) { return transportIcon(TransportIcon::Snap, kTextPrimary, s, false); });
  dumpFromIcon(dir, "transport.reverb.on", 18,
               [&](int s) { return transportIcon(TransportIcon::Reverb, kTransportReverb, s, true); });
  dumpFromIcon(dir, "transport.reverb.off", 18,
               [&](int s) { return transportIcon(TransportIcon::Reverb, kTransportReverb, s, false); });
  // The engaged states draw the glyph in the button's own background colour (transport_button.h:127).
  dumpFromIcon(dir, "transport.play.engaged", 18,
               [&](int s) { return transportIcon(TransportIcon::Pause, kControlBg, s, true); });

  // File pane (ui/icons.cpp; the shell calls at 18px, shell.cpp:1005).
  dumpFromIcon(dir, "file.new", 18, [&](int s) { return fileIcon(FileIcon::New, kTextPrimary, s); });
  dumpFromIcon(dir, "file.open", 18, [&](int s) { return fileIcon(FileIcon::Open, kTextPrimary, s); });
  dumpFromIcon(dir, "file.save", 18, [&](int s) { return fileIcon(FileIcon::Save, kTextPrimary, s); });
  dumpFromIcon(dir, "file.export", 18,
               [&](int s) { return fileIcon(FileIcon::Export, kTextPrimary, s); });

  // Opcode chip (ui/icons.cpp, 12px in the ARAM pane).
  dumpFromIcon(dir, "chip.accentHover", 12,
               [&](int s) { return chipIcon(kAccentHover, s); });
  dumpFromIcon(dir, "chip.faint", 12, [&](int s) { return chipIcon(kTextFaint, s); });

  // Piano-roll tool popup (copied drawings, 32px shown at 28px).
  dumpFromDraw(dir, "tool.pencil", 32, drawToolPencil);
  dumpFromDraw(dir, "tool.select", 32, drawToolSelect);
  dumpFromDraw(dir, "tool.move", 32, drawToolMove);
  dumpFromDraw(dir, "tool.delete", 32, drawToolDelete);

  // Custom cursors (copied drawings, 24x24).
  dumpFromDraw(dir, "cursor.scissors", 24, drawCursorScissors);
  dumpFromDraw(dir, "cursor.pencil", 24, drawCursorPencil);
  dumpFromDraw(dir, "cursor.stopsign", 24, drawCursorStopSign);

  // Window control glyphs (ui/shell.cpp:320,343 — text characters in the UI font, NOT drawings).
  dumpTextGlyph(dir, "glyph.window.minimize", QStringLiteral(u"\u2212"), 32, 16, kTextPrimary);
  dumpTextGlyph(dir, "glyph.window.maximize", QStringLiteral(u"\u25A1"), 32, 16, kTextPrimary);
  dumpTextGlyph(dir, "glyph.window.restore", QStringLiteral(u"\u2750"), 32, 16, kTextPrimary);
  dumpTextGlyph(dir, "glyph.window.close", QStringLiteral(u"\u2715"), 32, 16, kTextPrimary);
  // Zoom modal +/− (ui/cakewalk_zoom_widget.cpp:67-93) and the position display's em-dash placeholder
  // (ui/shell.cpp:1530).
  dumpTextGlyph(dir, "glyph.zoom.plus", QStringLiteral("+"), 16, 12, kTextPrimary);
  dumpTextGlyph(dir, "glyph.zoom.minus", QStringLiteral(u"\u2212"), 16, 12, kTextPrimary);
  dumpTextGlyph(dir, "glyph.placeholder.emdash", QStringLiteral(u"\u2014"), 32, 14, kTextPrimary);

  std::printf("%d glyph images written to %s\n", g_saved,
              QDir(dir).absolutePath().toUtf8().constData());
  return 0;
}
