#include "svg_icons.h"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QPainter>
#include <QRect>
#include <QSvgRenderer>

#include <algorithm>
#include <cmath>

namespace akseq::ui {

namespace {

// The default background's "low key and subtle" (the user's words). The sheet is a page of notation drawn as
// a watermark behind the editor: at full opacity it would compete with the notes and the grid, which are the
// things the user is actually reading. Tuned by looking at the sequencer view; see docs/STATE.
constexpr qreal kBackgroundOpacity = 0.075;

QByteArray readResource(const QString& path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return {};
  return file.readAll();
}

// The stored SVGs are authored with `currentColor`; the window-control files came from icon sites and kept a
// hard-coded black (or, for the Font Awesome minimise dash, NO fill at all, which SVG defines as black). All
// three are mapped onto the runtime colour here: an icon that stays black on a #191d25 surface is not an icon.
QByteArray recolour(QByteArray svg, const QColor& colour) {
  const QByteArray hex = colour.name(QColor::HexRgb).toLatin1();
  svg.replace("currentColor", hex);
  svg.replace("#000000", hex);
  svg.replace("#000", hex);
  // NO ROOT fill IS BLACK IN SVG. A document like the minimise glyph has a `<path>` with no fill attribute at
  // all, so it inherits the initial value — black — and the recolour above never sees a token to replace. Give
  // the root element the colour as its default fill. Documents that already declare `fill="none"` keep their
  // stroke-only look: only the missing case is filled in.
  const int svgTag = svg.indexOf("<svg");
  if (svgTag >= 0) {
    const int tagEnd = svg.indexOf('>', svgTag);
    if (tagEnd > svgTag) {
      const QByteArray tag = svg.mid(svgTag, tagEnd - svgTag);
      if (!tag.contains("fill=")) {
        svg.insert(svgTag + 4, QByteArray(" fill=\"") + hex + QByteArray("\""));
      }
    }
  }
  return svg;
}

// QSvgRenderer renders a document into a painter; the renderer itself is cheap to keep per content, and the
// two callers below (icons and the background) each have a natural cache key.
QPixmap renderDocument(const QByteArray& svg, const QSize& pixelSize, qreal dpr) {
  if (svg.isEmpty() || pixelSize.isEmpty()) return {};
  QSvgRenderer renderer(svg);
  if (!renderer.isValid()) return {};
  QPixmap pixmap(pixelSize);
  pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
  renderer.render(&painter);
  painter.end();
  pixmap.setDevicePixelRatio(dpr);
  return pixmap;
}

}  // namespace

bool svgAssetsAvailable() {
#ifdef AKSEQ_HAS_QT_SVG
  return !embeddedSvgIconIds().isEmpty();
#else
  return false;
#endif
}

QStringList embeddedSvgIconIds() {
  // The resource tree is walked once, and only for the "/icons" prefix. Qt's resource listing needs the
  // literal prefix; QDir on ":/icons" lists the embedded files without touching the filesystem.
  QStringList ids;
#ifdef AKSEQ_HAS_QT_SVG
  const QStringList entries = QDir(QStringLiteral(":/icons")).entryList(QStringList() << QStringLiteral("*.svg"),
                                                                        QDir::Files);
  for (const QString& entry : entries) {
    ids.push_back(entry.chopped(4));  // ".svg"
  }
  ids.sort();
#endif
  return ids;
}

bool svgIconAvailable(const QString& id) {
  if (id.isEmpty()) return false;
#ifdef AKSEQ_HAS_QT_SVG
  return QFile::exists(QStringLiteral(":/icons/%1.svg").arg(id));
#else
  return false;
#endif
}

QPixmap svgIconPixmap(const QString& id, const QColor& colour, int size, qreal dpr) {
  if (size <= 0 || dpr <= 0.0) return {};
  static QHash<QString, QPixmap> cache;
  const QString key = QStringLiteral("%1|%2|%3|%4").arg(id, colour.name(QColor::HexArgb)).arg(size).arg(dpr);
  if (const auto it = cache.constFind(key); it != cache.constEnd()) return it.value();
  const QByteArray svg = recolour(readResource(QStringLiteral(":/icons/%1.svg").arg(id)), colour);
  const QPixmap pixmap = renderDocument(svg, QSize(std::max(1, qRound(size * dpr)),
                                                   std::max(1, qRound(size * dpr))), dpr);
  if (!pixmap.isNull()) cache.insert(key, pixmap);
  return pixmap;
}

QPixmap svgBackgroundPixmap(const QSize& size, qreal dpr) {
  if (size.isEmpty() || dpr <= 0.0) return {};
  static QHash<QString, QPixmap> cache;
  const QString key = QStringLiteral("%1x%2|%3").arg(size.width()).arg(size.height()).arg(dpr);
  if (const auto it = cache.constFind(key); it != cache.constEnd()) return it.value();
#ifdef AKSEQ_HAS_QT_SVG
  const QByteArray svg = readResource(QStringLiteral(":/background/maestro.svg"));
  // THE PAGE KEEPS ITS OWN PROPORTIONS. maestro.svg is a portrait page (viewBox 612x792); stretching it to a
  // landscape body would smear its line work, so it is rendered into a transparent canvas at the page's own
  // aspect and centred in that canvas. The painter below decides where the page sits on the screen.
  QSvgRenderer renderer(svg);
  if (!renderer.isValid()) return {};
  const QSizeF document = renderer.defaultSize();
  if (document.isEmpty()) return {};
  const QSize pixel = QSize(std::max(1, qRound(size.width() * dpr)), std::max(1, qRound(size.height() * dpr)));
  const qreal scale = std::min(static_cast<qreal>(pixel.width()) / document.width(),
                               static_cast<qreal>(pixel.height()) / document.height());
  const QSizeF page(document.width() * scale, document.height() * scale);
  QPixmap pixmap(pixel);
  pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
  const QRectF target((pixel.width() - page.width()) / 2.0, (pixel.height() - page.height()) / 2.0,
                      page.width(), page.height());
  renderer.render(&painter, target);
  painter.end();
  pixmap.setDevicePixelRatio(dpr);
  cache.insert(key, pixmap);
  return pixmap;
#else
  return {};
#endif
}

void paintSvgBackgroundLeft(QPainter& painter, const QRect& rect) {
  if (rect.isEmpty()) return;
  const qreal dpr = painter.device() != nullptr ? painter.device()->devicePixelRatioF() : 1.0;
  // ENLARGED, LEFT, VERTICALLY CENTRED (the user's two follow-ups: "The maestro SVG should be enlarged and
  // ONLY shown on the background of when no song is loaded" and "please place it on the left side not middle
  // (the words are making it look weird)"). The page is scaled relative to the body's own height — so it
  // grows with the window — and bled slightly off the left edge, which crops the page's empty margin rather
  // than the artwork. The centred "no song" sentences then sit beside the artwork, not on top of it.
  constexpr qreal kPageAspect = 612.0 / 792.0;  // maestro.svg's viewBox
  constexpr qreal kScale = 1.18;               // taller than the body; the page's own margins absorb the growth
  constexpr qreal kLeftBleed = 0.06;           // fraction of the page's width that goes off the left edge
  const qreal pageHeight = rect.height() * kScale;
  const qreal pageWidth = pageHeight * kPageAspect;
  const QPixmap page = svgBackgroundPixmap(
      QSize(std::max(1, qRound(pageWidth)), std::max(1, qRound(pageHeight))), dpr);
  if (page.isNull()) return;
  const QPointF topLeft(rect.left() - pageWidth * kLeftBleed,
                        rect.top() + (rect.height() - pageHeight) / 2.0);
  painter.save();
  painter.setOpacity(kBackgroundOpacity);
  painter.drawPixmap(topLeft, page);
  painter.restore();
}

}  // namespace akseq::ui
