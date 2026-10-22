// svg_render.cpp — rasterize an SVG file to a transparent PNG at an exact pixel size.
//
// The workbench's preview uses this instead of a Python SVG library because it renders with QSvgRenderer
// — the same renderer a Qt app uses for SVG icons once Qt6::Svg is linked — so what the user sees in the
// preview is what the migrated app would draw. No background is painted: the PNG keeps the SVG's alpha.
//
// Usage:  svg_render <out.png> <size> <svg-file>
// The Qt runtime is deployed beside the exe by build_helpers.ps1; it runs windowless (no window is
// ever created), so it can be spawned from the workbench or any script.

#include <QGuiApplication>
#include <QPainter>
#include <QPixmap>
#include <QSvgRenderer>
#include <QFile>
#include <cstdio>

int main(int argc, char** argv) {
  QGuiApplication app(argc, argv);
  if (argc < 4) {
    std::fprintf(stderr, "usage: svg_render <out.png> <size> <svg-file>\n");
    return 2;
  }
  const QString out = QString::fromLocal8Bit(argv[1]);
  bool sizeOk = false;
  const int size = QString::fromLocal8Bit(argv[2]).toInt(&sizeOk);
  if (!sizeOk || size <= 0 || size > 4096) {
    std::fprintf(stderr, "svg_render: bad size '%s'\n", argv[2]);
    return 2;
  }
  QFile source(QString::fromLocal8Bit(argv[3]));
  if (!source.open(QIODevice::ReadOnly)) {
    std::fprintf(stderr, "svg_render: cannot open '%s'\n", argv[3]);
    return 2;
  }
  // NOTE: construct from the bytes, not from the QFile*. The QIODevice* overload reports every
  // document invalid on this Qt kit (measured 6.12.0: QString/QByteArray ctors parse the same
  // file as valid, the QIODevice one valid=0), so the bytes route is the reliable one.
  QSvgRenderer renderer(source.readAll());
  if (!renderer.isValid()) {
    std::fprintf(stderr, "svg_render: invalid SVG\n");
    return 3;
  }
  QPixmap pixmap(size, size);
  pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing, true);
  renderer.render(&painter, QRectF(0, 0, size, size));
  painter.end();
  if (!pixmap.save(out, "PNG")) {
    std::fprintf(stderr, "svg_render: cannot write '%s'\n", argv[1]);
    return 4;
  }
  return 0;
}
