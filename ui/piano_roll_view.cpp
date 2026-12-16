#include <QApplication>
#include "piano_roll_view.h"
#include "cakewalk_zoom_widget.h"
#include "svg_icons.h"

#include "akseq/loc/loc.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/song_edit.h"
#include "akseq/view/piano_roll.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRect>
#include <QResizeEvent>
#include <QScrollBar>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace akseq::ui {

// The seek ruler at the top of the notation pane is shown when popped out into an external window
// (otherwise the arrangement pane's single header ruler serves both aligned panes).
namespace {

// ---- THE SLUR FIGURE'S TWO DRAWING CONSTANTS, in device-independent pixels ----------------------
//
// The user's request (2026-10-15): "slurring should display as notation OVERLAPPING THE PREVIOUS NOTE
// very quickly and all the notes should change colour." The colour is the Theme's (`theme_.slurNote`);
// these two are the geometry, and they are PIXELS on purpose rather than ticks: the overlap is a drawing
// convention that must look the same at every zoom, and turning it into a duration would move the note in
// time to say something about how it is drawn.
constexpr int kSlurOverlapPx = 4;  // how far a slurred note runs back into the note it bends from
constexpr int kSlurArcLift = 7;    // how far the arc rises above the higher of the two note heads

int sampleVolumeAt(const std::vector<akseq::edit::EffectPoint>& pts, std::int32_t tick) {
  if (pts.empty() || tick < pts.front().tick) return 127;
  auto it = std::upper_bound(pts.begin(), pts.end(), tick,
                             [](std::int32_t t, const akseq::edit::EffectPoint& pt) { return t < pt.tick; });
  const std::size_t idx = static_cast<std::size_t>(it - pts.begin()) - 1;
  const auto& pt = pts[idx];
  if (pt.fadeStart && idx + 1 < pts.size()) {
    const auto& next = pts[idx + 1];
    if ((next.fadeEnd || next.cut) && next.tick > pt.tick && tick < next.tick) {
      const double frac = static_cast<double>(tick - pt.tick) / static_cast<double>(next.tick - pt.tick);
      return static_cast<int>(std::lround(pt.value + (next.value - pt.value) * frac));
    }
  }
  return pt.value;
}

QColor volumeShadeColor(const QColor& base, int level0to127) {
  const double t = std::clamp(static_cast<double>(level0to127) / 127.0, 0.0, 1.0);
  const double scale = 0.35 + 0.72 * t;
  return QColor(std::clamp(static_cast<int>(std::lround(base.red() * scale)), 0, 255),
                std::clamp(static_cast<int>(std::lround(base.green() * scale)), 0, 255),
                std::clamp(static_cast<int>(std::lround(base.blue() * scale)), 0, 255),
                base.alpha());
}

// ---- THE PAINTED TOOL CURSORS ----------------------------------------------------------------
//
// A cursor with an assigned SVG renders the SVG; these painted fallbacks draw the tool when no assignment
// exists (or the build has no Qt6::Svg). Their ink comes from the Theme — AGENTS.md §8's "one Theme, no
// colour literals outside theme.cpp / theme.h" — and each cache is keyed on those ink colours, so a theme
// switch recolours the cursor instead of leaving the previous palette's tool on screen. QCursor is a cheap
// handle, so the getters return by value.
static QCursor makeScissorsCursor(const Theme& theme) {
  QPixmap px(24, 24);
  px.fill(Qt::transparent);
  QPainter p(&px);
  p.setRenderHint(QPainter::Antialiasing, true);
  // Blades crossing at pivot (8, 8)
  p.setPen(QPen(theme.cursorOutline, 2.8, Qt::SolidLine, Qt::RoundCap));
  p.drawLine(QPointF(2, 2), QPointF(15, 15));
  p.drawLine(QPointF(2, 14), QPointF(15, 3));
  // Blade core
  p.setPen(QPen(theme.cursorBladeCore, 1.4, Qt::SolidLine, Qt::RoundCap));
  p.drawLine(QPointF(2, 2), QPointF(14, 14));
  p.drawLine(QPointF(2, 14), QPointF(14, 2));
  // Finger loops (handles)
  p.setPen(QPen(theme.cursorOutline, 2.2));
  p.setBrush(Qt::NoBrush);
  p.drawEllipse(QRectF(13, 13, 8, 8));
  p.drawEllipse(QRectF(13, 1, 8, 8));
  p.setPen(QPen(theme.cursorHandleHighlight, 1.2));
  p.drawEllipse(QRectF(13, 13, 8, 8));
  p.drawEllipse(QRectF(13, 1, 8, 8));
  // Pivot screw
  p.setPen(theme.cursorOutline);
  p.setBrush(theme.cursorPivot);
  p.drawEllipse(QRectF(6.5, 6.5, 3.5, 3.5));
  return QCursor(px, 2, 2);
}

static QCursor getScissorsCursor(const Theme& theme) {
  static QHash<QString, QCursor> cache;
  const QString key = theme.cursorOutline.name(QColor::HexArgb) +
                      theme.cursorBladeCore.name(QColor::HexArgb) +
                      theme.cursorHandleHighlight.name(QColor::HexArgb) +
                      theme.cursorPivot.name(QColor::HexArgb);
  if (const auto it = cache.constFind(key); it != cache.constEnd()) return it.value();
  const QCursor cursor = makeScissorsCursor(theme);
  cache.insert(key, cursor);
  return cursor;
}

static QCursor makePencilCursor(const Theme& theme) {
  QPixmap px(24, 24);
  px.fill(Qt::transparent);
  QPainter p(&px);
  p.setRenderHint(QPainter::Antialiasing, true);
  // Tip pointing to (0, 0)
  QPolygonF tip;
  tip << QPointF(0, 0) << QPointF(6, 1) << QPointF(1, 6);
  p.setPen(Qt::NoPen);
  p.setBrush(theme.cursorPencilTip);
  p.drawPolygon(tip);

  QPolygonF wood;
  wood << QPointF(6, 1) << QPointF(10, 5) << QPointF(5, 10) << QPointF(1, 6);
  p.setBrush(theme.cursorPencilWood);
  p.drawPolygon(wood);

  QPolygonF body;
  body << QPointF(10, 5) << QPointF(18, 13) << QPointF(13, 18) << QPointF(5, 10);
  p.setBrush(theme.cursorPencilBody);
  p.setPen(QPen(theme.cursorPencilBodyEdge, 1.0));
  p.drawPolygon(body);

  QPolygonF ferrule;
  ferrule << QPointF(18, 13) << QPointF(20, 15) << QPointF(15, 20) << QPointF(13, 18);
  p.setBrush(theme.cursorPencilFerrule);
  p.setPen(QPen(theme.cursorPencilFerruleEdge, 0.8));
  p.drawPolygon(ferrule);

  QPolygonF eraser;
  eraser << QPointF(20, 15) << QPointF(23, 18) << QPointF(18, 23) << QPointF(15, 20);
  p.setBrush(theme.cursorPencilEraser);
  p.setPen(QPen(theme.cursorPencilEraserEdge, 1.0));
  p.drawPolygon(eraser);
  return QCursor(px, 0, 0);
}

static QCursor getPencilCursor(const Theme& theme) {
  static QHash<QString, QCursor> cache;
  const QString key = theme.cursorPencilTip.name(QColor::HexArgb) +
                      theme.cursorPencilWood.name(QColor::HexArgb) +
                      theme.cursorPencilBody.name(QColor::HexArgb) +
                      theme.cursorPencilBodyEdge.name(QColor::HexArgb) +
                      theme.cursorPencilFerrule.name(QColor::HexArgb) +
                      theme.cursorPencilFerruleEdge.name(QColor::HexArgb) +
                      theme.cursorPencilEraser.name(QColor::HexArgb) +
                      theme.cursorPencilEraserEdge.name(QColor::HexArgb);
  if (const auto it = cache.constFind(key); it != cache.constEnd()) return it.value();
  const QCursor cursor = makePencilCursor(theme);
  cache.insert(key, cursor);
  return cursor;
}

static QCursor makeStopSignCursor(const Theme& theme) {
  QPixmap px(24, 24);
  px.fill(Qt::transparent);
  QPainter p(&px);
  p.setRenderHint(QPainter::Antialiasing, true);
  // Red circle with slash
  p.setPen(QPen(theme.cursorStopSign, 2.5));
  p.setBrush(theme.cursorStopSignFill);
  p.drawEllipse(QRectF(3, 3, 18, 18));
  p.setPen(QPen(theme.cursorStopSign, 2.5, Qt::SolidLine, Qt::RoundCap));
  p.drawLine(QPointF(6.5, 6.5), QPointF(17.5, 17.5));
  return QCursor(px, 12, 12);
}

static QCursor getStopSignCursor(const Theme& theme) {
  static QHash<QString, QCursor> cache;
  const QString key =
      theme.cursorStopSign.name(QColor::HexArgb) + theme.cursorStopSignFill.name(QColor::HexArgb);
  if (const auto it = cache.constFind(key); it != cache.constEnd()) return it.value();
  const QCursor cursor = makeStopSignCursor(theme);
  cache.insert(key, cursor);
  return cursor;
}

// ---- THE USER'S ASSIGNED CURSOR SVGs ----------------------------------------------------------
//
// The three custom cursors above are PAINTED in code, and the user replaced each through
// tools/icon_workbench (`cursor.pencil`, `cursor.scissors`, `cursor.stopsign`). A cursor with an assignment
// renders its SVG; one without keeps the painting — and so does a kit without Qt6::Svg, so the viewport never
// loses its cursor.
//
// ORIENTATION IS NOT COSMETIC HERE. The stored SVGs are 24x24 lucide drawings whose action point is not where
// the workbench recorded the painted cursor's hotspot: the pencil's tip is at the BOTTOM-left and the
// scissors' blades point RIGHT, while the painted cursors' tips are at the top-left (hotspots (0,0)/(2,2)).
// Rendered as-is, the pixels the user aims with would sit up to 20px from the click point — the note would be
// drawn 20px away from where the pencil looks. Each flag below flips the glyph so its action point lands on
// the recorded hotspot:
//   * pencil: flip vertically -> tip at the top-left, shifted (-2,-2) so the tip sits ON (0,0);
//   * scissors: flip horizontally -> blades left and loops right, like the painted cursor, shifted (-2,-2) so
//     the upper blade tip sits on (2,2);
//   * stop sign: symmetric; its centre already is the recorded (12,12).
//
// COLOUR: the stored SVGs are monochrome, so each takes the theme colour its painted twin's ink used —
// textPrimary for the pencil and scissors, warning for the stop sign (the painted one is red). A 1px halo in
// the shell's darkest surface colour is drawn under the glyph, because a cursor has to stay visible over BOTH
// the dark panes and the light note rectangles; the painted cursors solved the same problem with light cores.
static QPixmap assignedCursorPixmap(const Theme& theme, const char* id, const QColor& ink, bool flipX,
                                    bool flipY, const QPoint& shift) {
  if (id == nullptr) return {};
  const QString name = QString::fromLatin1(id);
  if (!svgIconAvailable(name)) return {};
  // A mouse-move must not rasterise an SVG, so the composed cursor is cached. The key covers everything that
  // changes a pixel: the id, the theme colour (a theme switch must recolour), the flips and the shift.
  static QHash<QString, QPixmap> cache;
  const QString key = QStringLiteral("%1|%2|%3|%4|%5|%6")
                          .arg(name, ink.name(QColor::HexArgb))
                          .arg(flipX)
                          .arg(flipY)
                          .arg(shift.x())
                          .arg(shift.y());
  if (const auto it = cache.constFind(key); it != cache.constEnd()) return it.value();

  constexpr int kCursorSize = 24;
  const QPixmap plain = svgIconPixmap(name, ink, kCursorSize, 1.0);
  if (plain.isNull()) return {};
  QImage glyph = plain.toImage();
  if (flipX || flipY) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    // Qt 6.12's spelling: `QImage::mirrored` is deprecated (C4996 + /WX) in favour of `flipped`. The flags
    // mean the same thing — Horizontal mirrors about the vertical axis, Vertical about the horizontal one.
    Qt::Orientations flip;
    if (flipX) flip |= Qt::Horizontal;
    if (flipY) flip |= Qt::Vertical;
    glyph = glyph.flipped(flip);
#else
    glyph = glyph.mirrored(flipX, flipY);
#endif
  }
  QImage halo(glyph.size(), QImage::Format_ARGB32_Premultiplied);
  halo.fill(Qt::transparent);
  {
    QPainter hp(&halo);
    hp.drawImage(0, 0, glyph);
    hp.setCompositionMode(QPainter::CompositionMode_SourceIn);
    hp.fillRect(halo.rect(), theme.windowBg);
  }
  QPixmap pixmap(kCursorSize, kCursorSize);
  pixmap.fill(Qt::transparent);
  {
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::SmoothPixmapTransform, false);
    const QPoint neighbours[] = {QPoint(-1, 0), QPoint(1, 0), QPoint(0, -1), QPoint(0, 1)};
    for (const QPoint& offset : neighbours) p.drawImage(shift + offset, halo);
    p.drawImage(shift, glyph);
  }
  cache.insert(key, pixmap);
  return pixmap;
}

// The tool popup's glyph id + ink colour, kept beside the popup that uses them. The four ids are individual
// workbench entries (`tool.pencil` ... `tool.delete`), so the user can assign one shape and leave the others
// painted. The SVG is monochrome, so it is recoloured to the colour the painted glyph's dominant ink used.
const char* toolSvgId(PianoRollTool tool) {
  switch (tool) {
    case PianoRollTool::Pencil: return "tool.pencil";
    case PianoRollTool::Select: return "tool.select";
    case PianoRollTool::Move:   return "tool.move";
    case PianoRollTool::Delete: return "tool.delete";
    case PianoRollTool::Line:   return nullptr;
  }
  return nullptr;
}

QColor toolSvgInk(PianoRollTool tool, const Theme& theme) {
  switch (tool) {
    case PianoRollTool::Pencil: return theme.textPrimary;  // the painted pencil is yellow, but its SVG is a
                                                           // monochrome line drawing: white ink reads at 28px
    case PianoRollTool::Select: return theme.accent;
    case PianoRollTool::Move:   return theme.accentHover;
    case PianoRollTool::Delete: return theme.warning;
    case PianoRollTool::Line:   return theme.accent;
  }
  return theme.textPrimary;
}

// The cursor the viewport gets: the assigned SVG (oriented onto the recorded hotspot) when present, else the
// painted cursor from above.
static QCursor pencilCursor(const Theme& theme) {
  if (const QPixmap px = assignedCursorPixmap(theme, "cursor.pencil", theme.textPrimary, /*flipX=*/false,
                                              /*flipY=*/true, QPoint(-2, -2));
      !px.isNull()) {
    return QCursor(px, 0, 0);  // the workbench's recorded hotspot
  }
  return getPencilCursor(theme);
}

static QCursor scissorsCursor(const Theme& theme) {
  if (const QPixmap px = assignedCursorPixmap(theme, "cursor.scissors", theme.textPrimary, /*flipX=*/true,
                                              /*flipY=*/false, QPoint(-2, -2));
      !px.isNull()) {
    return QCursor(px, 2, 2);  // the workbench's recorded hotspot
  }
  return getScissorsCursor(theme);
}

static QCursor stopSignCursor(const Theme& theme) {
  if (const QPixmap px = assignedCursorPixmap(theme, "cursor.stopsign", theme.warning, /*flipX=*/false,
                                              /*flipY=*/false, QPoint(0, 0));
      !px.isNull()) {
    return QCursor(px, 12, 12);  // the workbench's recorded hotspot (the circle's centre)
  }
  return getStopSignCursor(theme);
}

}  // namespace

ToolPopupWidget::ToolPopupWidget(const Theme& theme, ToolCallback onSelect,
                                 PianoRollTool currentTool, QWidget* parent, bool includeLineTool)
    : QWidget(parent, Qt::Popup | Qt::FramelessWindowHint),
      onSelect_(std::move(onSelect)),
      currentTool_(currentTool),
      theme_(theme) {
  setAttribute(Qt::WA_DeleteOnClose, true);
  setFixedSize(includeLineTool ? 284 : 230, 90);

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(6, 6, 6, 6);
  layout->setSpacing(4);

  auto* buttonRow = new QHBoxLayout();
  buttonRow->setContentsMargins(0, 0, 0, 0);
  buttonRow->setSpacing(4);

  descLabel_ = new QLabel(this);
  descLabel_->setAlignment(Qt::AlignCenter);
  descLabel_->setFont(theme_.uiFont(-2));
  descLabel_->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(theme_.textDim.name()));

  const auto makeToolBtn = [this](PianoRollTool tool, const std::string& descKey) {
    auto* btn = new QPushButton(this);
    btn->setFixedSize(50, 46);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setToolTip(QString::fromStdString(akseq::loc::tr(descKey)));

    // THE ASSIGNED SVG FIRST (ui/svg_icons.h), then the painted glyph. Each tool is a separate workbench id,
    // so one can be assigned while another stays painted; the monochrome SVG takes the tool's semantic theme
    // colour, and the 2x pixmap keeps it sharp on a scaled display. All four are painted today — the four
    // stored tool.* files were duplicates made by the workbench's 2026-10-21 auto-store bug and are
    // quarantined in tools/icon_workbench/svg/_leaked/ — but a future store installs itself with no code change.
    QIcon toolIcon;
    if (const char* svgId = toolSvgId(tool); svgId != nullptr) {
      const QString id = QString::fromLatin1(svgId);
      const QColor ink = toolSvgInk(tool, theme_);
      const QPixmap normal = svgIconPixmap(id, ink, 32, 1.0);
      if (!normal.isNull()) {
        toolIcon = QIcon(normal);
        const QPixmap hidpi = svgIconPixmap(id, ink, 32, 2.0);
        if (!hidpi.isNull()) toolIcon.addPixmap(hidpi);
      }
    }
    if (toolIcon.isNull()) {
      QPixmap px(32, 32);
      px.fill(Qt::transparent);
      {
        QPainter p(&px);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (tool == PianoRollTool::Pencil) {
          p.setBrush(QColor(245, 195, 35));
          p.setPen(Qt::black);
          QPolygonF b;
          b << QPointF(10, 6) << QPointF(22, 18) << QPointF(18, 22) << QPointF(6, 10);
          p.drawPolygon(b);
          p.setBrush(Qt::black);
          QPolygonF tip;
          tip << QPointF(3, 7) << QPointF(7, 3) << QPointF(2, 2);
          p.drawPolygon(tip);
        } else if (tool == PianoRollTool::Select) {
          QPolygonF arr;
          arr << QPointF(8, 6) << QPointF(8, 24) << QPointF(14, 19) << QPointF(22, 19);
          p.setPen(QPen(Qt::white, 1.5));
          p.setBrush(theme_.accent);
          p.drawPolygon(arr);
        } else if (tool == PianoRollTool::Move) {
          p.setPen(QPen(theme_.accentHover, 2.5, Qt::SolidLine, Qt::RoundCap));
          p.drawLine(16, 6, 16, 26);
          p.drawLine(6, 16, 26, 16);
          p.setPen(QPen(Qt::white, 1.2));
          p.drawLine(16, 6, 16, 26);
          p.drawLine(6, 16, 26, 16);
        } else if (tool == PianoRollTool::Delete) {
          p.setPen(QPen(QColor(235, 75, 90), 2.0));
          p.setBrush(QColor(235, 75, 90, 80));
          p.drawRoundedRect(QRectF(8, 10, 16, 16), 5, 5);
          p.drawLine(6, 10, 26, 10);
          p.drawLine(12, 6, 20, 6);
        } else if (tool == PianoRollTool::Line) {
          p.setPen(QPen(theme_.accentHover, 2.2, Qt::SolidLine, Qt::RoundCap));
          p.drawLine(QPointF(6, 25), QPointF(26, 7));
          p.setPen(QPen(theme_.windowBg, 1.0));
          p.setBrush(theme_.accent);
          p.drawEllipse(QPointF(6, 25), 3.2, 3.2);
          p.drawEllipse(QPointF(16, 16), 2.8, 2.8);
          p.drawEllipse(QPointF(26, 7), 3.2, 3.2);
        }
      }
      toolIcon = QIcon(px);
    }
    btn->setIcon(toolIcon);
    btn->setIconSize(QSize(28, 28));

    const bool isCurrent = (currentTool_ == tool);
    btn->setStyleSheet(QStringLiteral(
        "QPushButton { background: %1; border: 1.5px solid %2; border-radius: 6px; } "
        "QPushButton:hover { background: %3; border: 1.5px solid %4; }")
        .arg(isCurrent ? theme_.controlBgHover.name() : theme_.controlBg.name(),
             isCurrent ? theme_.accent.name() : theme_.border.name(),
             theme_.controlBgHover.name(),
             theme_.accentHover.name()));

    btn->installEventFilter(this);
    btn->setProperty("tool_desc", QString::fromStdString(akseq::loc::tr(descKey)));

    QObject::connect(btn, &QPushButton::clicked, [this, tool]() {
      if (roll_ != nullptr) roll_->setTool(tool);
      if (onSelect_) onSelect_(tool);
      close();
    });

    return btn;
  };

  buttonRow->addWidget(makeToolBtn(PianoRollTool::Pencil, "tool.pencil.desc"));
  if (includeLineTool) {
    buttonRow->addWidget(makeToolBtn(PianoRollTool::Line, "tool.line.desc"));
  }
  buttonRow->addWidget(makeToolBtn(PianoRollTool::Select, "tool.select.desc"));
  buttonRow->addWidget(makeToolBtn(PianoRollTool::Move, "tool.move.desc"));
  buttonRow->addWidget(makeToolBtn(PianoRollTool::Delete, "tool.delete.desc"));

  layout->addLayout(buttonRow);
  layout->addWidget(descLabel_);

  setStyleSheet(QStringLiteral(
      "ToolPopupWidget { background: %1; border: 1.5px solid %2; border-radius: 8px; }")
      .arg(theme_.windowBg.name(), theme_.accent.name()));

  std::string initKey = "tool.pencil.desc";
  if (currentTool_ == PianoRollTool::Line) initKey = "tool.line.desc";
  else if (currentTool_ == PianoRollTool::Select) initKey = "tool.select.desc";
  else if (currentTool_ == PianoRollTool::Move) initKey = "tool.move.desc";
  else if (currentTool_ == PianoRollTool::Delete) initKey = "tool.delete.desc";
  descLabel_->setText(QString::fromStdString(akseq::loc::tr(initKey)));
}

ToolPopupWidget::ToolPopupWidget(PianoRollView* roll, const Theme& theme, QWidget* parent)
    : ToolPopupWidget(theme, [roll](PianoRollTool t) { if (roll != nullptr) roll->setTool(t); },
                      roll != nullptr ? roll->currentTool() : PianoRollTool::Pencil, parent) {
  roll_ = roll;
}

bool ToolPopupWidget::eventFilter(QObject* watched, QEvent* event) {
  if (event->type() == QEvent::Enter) {
    const QString desc = watched->property("tool_desc").toString();
    if (!desc.isEmpty() && descLabel_ != nullptr) descLabel_->setText(desc);
  }
  return QWidget::eventFilter(watched, event);
}

PianoRollView::PianoRollView(QWidget* parent) : QAbstractScrollArea(parent) {
  setFrameShape(QFrame::NoFrame);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  viewport()->setAutoFillBackground(false);
  viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
  viewport()->setMouseTracking(true);
  setMouseTracking(true);
  viewport()->setFocusPolicy(Qt::StrongFocus);
  setFocusPolicy(Qt::StrongFocus);
  // NAMED SO A CHECK CAN ADDRESS IT. The notation is the one pane a screenshot cannot verify by itself:
  // its vertical scroll decides whether any note is on screen at all, and a selected track whose notes sit
  // below the visible rows paints an empty grid that looks exactly like a pane that draws nothing. The
  // debug seam's `akseq_ui_geometry` / `akseq_ui_wheel` address widgets BY NAME, and this pane had none —
  // so the scroll could not be moved from a script and the first attempt at this very check captured the
  // empty grid. The name is the one the seam reports.
  setObjectName(QStringLiteral("notationPane"));

  // Ruler cap widget at the top of the vertical scrollbar track:
  rulerCornerCap_ = new QWidget(this);
  rulerCornerCap_->setFixedHeight(rulerHeight());
  rulerCornerCap_->setFixedWidth(metrics::kScrollBarThickness);
  rulerCornerCap_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  rulerCornerCap_->setStyleSheet(QStringLiteral("background: %1; border-bottom: 1px solid %2;")
                                     .arg(theme_.headerBg.name(), theme_.border.name()));
  addScrollBarWidget(rulerCornerCap_, Qt::AlignTop);

  // Cakewalk vertical zoom interface at the bottom of the vertical scrollbar:
  vZoomWidget_ = new CakewalkZoomWidget(Qt::Vertical, this);
  vZoomWidget_->setTheme(theme_);
  vZoomWidget_->setZoomRange(0.25, 4.0);
  vZoomWidget_->setZoomQuery([this]() { return verticalZoom_; });
  vZoomWidget_->setZoomStep([this](bool zoomIn) {
    setVerticalZoom(zoomIn ? verticalZoom_ * 1.25 : verticalZoom_ / 1.25);
  });
  vZoomWidget_->setZoomContinuous([this](double z) {
    setVerticalZoom(z);
  });
  addScrollBarWidget(vZoomWidget_, Qt::AlignBottom);

  // Cakewalk horizontal zoom interface to the right of the horizontal scrollbar:
  hZoomWidget_ = new CakewalkZoomWidget(Qt::Horizontal, this);
  hZoomWidget_->setTheme(theme_);
  hZoomWidget_->setZoomRange(0.0001, 10.0);
  hZoomWidget_->setZoomQuery([this]() {
    return scale_ != nullptr ? scale_->pixelsPerTick() : effectivePixelsPerTick();
  });
  hZoomWidget_->setZoomStep([this](bool zoomIn) {
    zoomBy(zoomIn ? 1.25 : 1.0 / 1.25);
  });
  hZoomWidget_->setZoomContinuous([this](double newPpt) {
    setScalePixelsPerTick(newPpt);
  });
  addScrollBarWidget(hZoomWidget_, Qt::AlignRight);
}

void PianoRollView::setTheme(const Theme& theme) {
  theme_ = theme;
  if (vZoomWidget_ != nullptr) vZoomWidget_->setTheme(theme_);
  if (hZoomWidget_ != nullptr) hZoomWidget_->setTheme(theme_);
  if (rulerCornerCap_ != nullptr) {
    rulerCornerCap_->setStyleSheet(QStringLiteral("background: %1; border-bottom: 1px solid %2;")
                                       .arg(theme_.headerBg.name(), theme_.border.name()));
  }
  invalidateStaticCache();
  viewport()->update();
}

void PianoRollView::setSequence(const akseq::codec::akao::Sequence* seq, const QString& title) {
  seq_ = seq;
  title_ = title;
  hasLayout_ = false;
  pixelsPerTick_ = 0.0;
  trackVolumePoints_.clear();
  trackVolumeLoaded_.clear();
  invalidateStaticCache();
  playheadTick_ = 0;
  seqPpqn_ = (seq != nullptr && seq->ppqn > 0) ? seq->ppqn : 48;
  viewport()->update();
}

void PianoRollView::setShowNoteVolumeGradient(bool enabled) {
  if (showNoteVolumeGradient_ == enabled) return;
  showNoteVolumeGradient_ = enabled;
  invalidateStaticCache();
  viewport()->update();
}

void PianoRollView::setShowNotePitchBends(bool enabled) {
  if (showNotePitchBends_ == enabled) return;
  showNotePitchBends_ = enabled;
  invalidateStaticCache();
  viewport()->update();
}

const std::vector<akseq::edit::EffectPoint>& PianoRollView::volumePointsForTrack(int track) const {
  static const std::vector<akseq::edit::EffectPoint> kEmpty;
  if (seq_ == nullptr || track < 0 || track >= static_cast<int>(seq_->tracks.size())) {
    return kEmpty;
  }
  const std::size_t n = seq_->tracks.size();
  if (trackVolumePoints_.size() != n) {
    trackVolumePoints_.assign(n, {});
    trackVolumeLoaded_.assign(n, false);
  }
  const std::size_t idx = static_cast<std::size_t>(track);
  if (!trackVolumeLoaded_[idx]) {
    auto lanes = akseq::edit::effectLanes(*seq_, static_cast<std::uint8_t>(track));
    for (auto& lane : lanes) {
      if (lane.kind == akseq::edit::EffectKind::Volume) {
        trackVolumePoints_[idx] = std::move(lane.points);
        break;
      }
    }
    trackVolumeLoaded_[idx] = true;
  }
  return trackVolumePoints_[idx];
}

void PianoRollView::setPlayheadTick(std::int32_t tick) {
  if (playheadTick_ == tick) return;
  playheadTick_ = tick;
  // NO REPAINT HERE, and that is not an optimization sneaking a behaviour change in: nothing this pane
  // paints reads `playheadTick_` — the one bar the user sees is `PlayheadOverlay`'s, which schedules
  // its own narrow strips. The old full `viewport()->update()` per tick made every playing frame
  // re-blit the whole static cache and re-run the live layer for a value this surface never draws.
  // The stored tick stays for the self-tests and the scrub path.
}

void PianoRollView::setSelectedEvent(int track, std::size_t eventIndex) {
  if (track < 0) {
    if (selectedEventTrack_ < 0 && selectedNotes_.empty()) return;
    selectedEventTrack_ = -1;
    selectedEventIndex_ = 0;
    selectedNotes_.clear();
  } else {
    selectedEventTrack_ = track;
    selectedEventIndex_ = eventIndex;
    selectedNotes_.clear();
    selectedNotes_.insert({track, eventIndex});
  }
  invalidateStaticCache();  // the selection outline is drawn into the cached layer
  viewport()->update();
}

void PianoRollView::clearSelection() {
  selectedEventTrack_ = -1;
  selectedEventIndex_ = 0;
  selectedNotes_.clear();
  invalidateStaticCache();
  viewport()->update();
}

PianoRollView::SelectAllResult PianoRollView::selectAllNotes() {
  SelectAllResult result;
  if (seq_ == nullptr || seq_->tracks.empty()) return result;

  auto collectTrack = [&](int t, std::vector<std::pair<int, std::size_t>>& out) {
    if (t < 0 || t >= static_cast<int>(seq_->tracks.size())) return;
    const auto& events = seq_->tracks[static_cast<std::size_t>(t)].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      const auto& ev = events[i];
      if (ev.category == akseq::codec::akao::Category::Note && ev.key >= 0) {
        out.emplace_back(t, i);
      }
    }
  };

  const int targetTrack =
      (selectedTrack_ >= 0 && selectedTrack_ < static_cast<int>(seq_->tracks.size()))
          ? selectedTrack_
          : -1;

  std::vector<std::pair<int, std::size_t>> trackNotes;
  if (targetTrack >= 0) {
    collectTrack(targetTrack, trackNotes);
  }

  bool allInTrackSelected = !trackNotes.empty();
  for (const auto& item : trackNotes) {
    if (selectedNotes_.count(item) == 0) {
      allInTrackSelected = false;
      break;
    }
  }

  if (targetTrack >= 0 && !trackNotes.empty() && !allInTrackSelected) {
    selectedNotes_.clear();
    for (const auto& item : trackNotes) selectedNotes_.insert(item);
    selectedEventTrack_ = trackNotes.front().first;
    selectedEventIndex_ = trackNotes.front().second;
    result.selectedAllTracks = false;
    result.track = targetTrack;
    result.count = selectedNotes_.size();
  } else {
    selectedNotes_.clear();
    for (int t = 0; t < static_cast<int>(seq_->tracks.size()); ++t) {
      std::vector<std::pair<int, std::size_t>> notes;
      collectTrack(t, notes);
      for (const auto& item : notes) selectedNotes_.insert(item);
    }
    if (!trackNotes.empty()) {
      selectedEventTrack_ = trackNotes.front().first;
      selectedEventIndex_ = trackNotes.front().second;
    } else if (!selectedNotes_.empty()) {
      selectedEventTrack_ = selectedNotes_.begin()->first;
      selectedEventIndex_ = selectedNotes_.begin()->second;
    } else {
      selectedEventTrack_ = -1;
      selectedEventIndex_ = 0;
    }
    result.selectedAllTracks = true;
    result.track = -1;
    result.count = selectedNotes_.size();
  }

  invalidateStaticCache();
  viewport()->update();
  emit noteSelected(selectedEventTrack_, selectedEventIndex_);
  return result;
}

bool PianoRollView::isNoteSelected(int track, std::size_t eventIndex) const {
  if (!selectedNotes_.empty()) {
    return selectedNotes_.count({track, eventIndex}) > 0;
  }
  return selectedEventTrack_ >= 0 && track == selectedEventTrack_ && eventIndex == selectedEventIndex_;
}

void PianoRollView::setSnapMode(int mode) {
  // SUPERSEDED BY `setSnapGrid`, kept because the mode is still part of the view's public surface and the old
  // three-state ladder maps onto the new grid exactly: off -> disabled, beat -> quarter, measure -> measure.
  snapGrid_.enabled = mode != 0;
  snapGrid_.unit = mode == 0 ? akseq::ui::SnapUnit::Quarter
                             : (mode == 1 ? akseq::ui::SnapUnit::Quarter : akseq::ui::SnapUnit::Measure);
  snapMode_ = std::clamp(mode, 0, 2);
  viewport()->update();
}

void PianoRollView::setSnapGrid(const akseq::ui::SnapGrid& grid, int ticksPerBeat, int beatsPerMeasure,
                                double bpm) {
  const int nextTpb = std::max(1, ticksPerBeat);
  const int nextBeats = std::max(1, beatsPerMeasure);
  const double nextBpm = bpm > 0.0 ? bpm : 120.0;
  if (snapGrid_ == grid && snapTicksPerBeat_ == nextTpb &&
      snapBeatsPerMeasure_ == nextBeats && std::abs(snapBpm_ - nextBpm) < 1e-6) {
    return;
  }
  snapGrid_ = grid;
  snapTicksPerBeat_ = nextTpb;
  snapBeatsPerMeasure_ = nextBeats;
  snapBpm_ = nextBpm;
  snapMode_ = grid.enabled ? 1 : 0;  // the legacy readout, kept in step rather than left saying "off"
  if (!grid.enabled && snapGuideTick_ != -1) {
    snapGuideTick_ = -1;
    emit snapGuideChanged(-1);
  }
  viewport()->update();
}

// THE ONE PLACE A DRAG ASKS THE GRID WHAT TO DO (the user's Snap To / Snap By, 2026-10-24). `raw` is where the
// pointer would put the edge; `anchor` is where that edge started the gesture. Snap To rounds `raw` onto the grid; Snap
// By rounds the DISTANCE travelled and keeps the anchor's offset — "moves your data by the amount of the grid
// resolution, keeping its current relative offset intact".
std::int32_t PianoRollView::applySnapToDrag(std::int32_t raw, std::int32_t anchor) const {
  if (!snapGrid_.enabled) return raw;
  const int perBeat = meterTicksPerBeat_ > 0 ? meterTicksPerBeat_ : seqPpqn_;
  const int beats = meterBeatsPerMeasure_ > 0 ? meterBeatsPerMeasure_ : 4;
  if (snapGrid_.when == akseq::ui::SnapWhen::By) {
    const std::int32_t delta = raw - anchor;
    const int stepped = snapGrid_.snapDelta(static_cast<int>(delta), perBeat, beats, snapBpm_, pixelsPerTick());
    return anchor + stepped;
  }
  const int step = snapGrid_.stepTicks(perBeat, beats, snapBpm_, pixelsPerTick());
  if (step <= 1) return raw;
  return (raw / step) * step;
}

void PianoRollView::updateSnapGuide(int x, int y) {
  auto clearGuide = [this]() {
    if (snapGuideTick_ != -1) {
      snapGuideTick_ = -1;
      viewport()->update();
      emit snapGuideChanged(-1);
    }
  };
  if (!snapGrid_.enabled) {
    clearGuide();
    return;
  }
  const int drawLeft = std::max(dividerX(), xForTick(0));
  if (x < drawLeft ||
      (y >= 0 && (x >= viewport()->width() || y < rulerHeight() || y >= viewport()->height()))) {
    clearGuide();
    return;
  }
  const std::int32_t raw = std::max<std::int32_t>(0, tickForX(x));
  std::int32_t snapped = raw;
  // SNAP BY IS RELATIVE, so while a drag is in flight the line belongs at the position the drag has already resolved —
  // that is the tick the note will actually move to. Without a drag there is no offset to keep, and the note-start
  // cell boundary is where a new note starts.
  if (snapGrid_.when == akseq::ui::SnapWhen::By && noteDrag_ != DragKind::None) {
    if (noteDrag_ == DragKind::Move) {
      snapped = dragPendingTick_;
    } else if (noteDrag_ == DragKind::ResizeStart) {
      snapped = dragPendingStartTick_;
    } else if (dragPendingTicks_ > 0) {
      snapped = dragOriginalStartTick_ + dragPendingTicks_;
    }
  } else {
    const int step = snapGrid_.stepTicks(snapTicksPerBeat_, snapBeatsPerMeasure_, snapBpm_, pixelsPerTick());
    if (step > 1) {
      snapped = (raw / step) * step;
    }
  }
  if (snapped == snapGuideTick_) return;
  snapGuideTick_ = snapped;
  // A REPAINT OF THE LIVE LAYER ONLY. The line is not part of the cached static layer, so following the pointer
  // costs the same as moving the selection rather than a full cache rebuild.
  viewport()->update();
  emit snapGuideChanged(snapGuideTick_);
}

void PianoRollView::setSyncedSnapGuide(std::int32_t tick) {
  const std::int32_t next = (snapGrid_.enabled && tick >= 0) ? tick : -1;
  if (next == snapGuideTick_) return;
  snapGuideTick_ = next;
  viewport()->update();
}

std::int32_t PianoRollView::snapGuideForCheck(int x) {
  updateSnapGuide(x);
  return snapGuideTick_;
}

void PianoRollView::leaveEvent(QEvent* event) {
  if (snapGuideTick_ != -1) {
    snapGuideTick_ = -1;
    viewport()->update();
    emit snapGuideChanged(-1);
  }
  QAbstractScrollArea::leaveEvent(event);
}

void PianoRollView::setSoundingKeys(std::vector<int> keys) {
  std::sort(keys.begin(), keys.end());
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  if (keys == soundingKeys_) return;
  soundingKeys_ = std::move(keys);
  // The axis carries the highlight and is cached, so it has to be rebuilt.
  viewport()->update();
}

void PianoRollView::setZoom(double pixelsPerTick) {
  pixelsPerTick_ = std::clamp(pixelsPerTick, 0.0005, 8.0);
  hasLayout_ = false;
  invalidateStaticCache();
  viewport()->update();
  updateScrollBars();
}

void PianoRollView::setSelectedTrack(int track) {
  if (selectedTrack_ == track) return;
  selectedTrack_ = track;
  invalidateStaticCache();
  // THE LAYOUT MUST BE REBUILT, NOT ONLY REPAINTED.
  //
  // `invalidateStaticCache` drops the PAINT cache; the LAYOUT is a separate thing, kept alive by `hasLayout_`
  // and keyed on `cacheSelectedTrack_`. Selecting another track changed which track is drawn but left the old
  // layout's key range in place - so the row height and the pitch column kept describing the PREVIOUS track.
  // Measured: `--track 1`, `--track 3` and `--track 5` all reported `keyLow=19 keyHigh=81 rowHeight=5`, the
  // range of all sixteen tracks, because the first layout built (with everything) was never discarded.
  //
  // This is the defect behind "the note previews are so odd": the notes were in the right order at the right
  // rows, but the column was sized for sixty-three semitones instead of the selected track's eight.
  hasLayout_ = false;
  rebuildLayout();
  viewport()->update();
}

void PianoRollView::refitToPane() {
  pixelsPerTick_ = 0.0;  // 0 means "fit": resolved in rebuildLayout against the live pane width
  hasLayout_ = false;
  invalidateStaticCache();
  viewport()->update();
  updateScrollBars();
}

void PianoRollView::zoomBy(double factor) {
  if (factor <= 0.0) return;
  // If the shared timeline scale exists, zoom it and notify all panes.
  if (scale_ != nullptr) {
    auto* mutableScale = const_cast<TimelineScale*>(scale_);
    if (mutableScale != nullptr) {
      // ANIMATED, like the wheel: the Cakewalk buttons and the Ctrl+Shift+/- shortcut set a target
      // and the shell's pump glides there. The anchor is the body's left edge, so the tick already at
      // the edge stays there — the old zoomBy kept the scroll PIXEL constant, which silently changed
      // which tick sat at the edge: an instant content jump on every press. Direct zoom stays
      // available where a settled scale is wanted in one step (setZoom, and the restored-from-
      // settings path).
      mutableScale->zoomToward(factor, static_cast<double>(scale_->originX()));
      applyScale();
      emit scaleChanged();
      return;
    }
  }

  // Fallback for standalone pane before scale is attached:
  const double current = pixelsPerTick();
  const double target = current * factor;
  if (target <= current && std::abs(target - current) < 1e-9) return;
  setZoom(target);
}

void PianoRollView::wheelEvent(QWheelEvent* event) {
  // Ctrl (or Cmd) + wheel zooms about the pointer
  if (event->modifiers() & Qt::ControlModifier) {
    const double delta = event->angleDelta().y();
    if (delta == 0) return;
    // CONTINUOUS, NOT ONE-STEP-PER-EVENT. A notched wheel sends one event per 120 units, so a 15%
    // step per notch lands exactly where the old stepped code did; but high-resolution wheels and
    // trackpads send many small deltas, and treating each as a full 1.15 step turned a gentle pinch
    // into a jackhammer. Sizing the factor BY the delta makes every device proportional — and a zoom
    // whose amount matches the gesture is what makes zooming feel smooth rather than merely fast.
    const double factor = zoomFactorForWheelDelta(delta);
    if (scale_ != nullptr) {
      auto* mutableScale = const_cast<TimelineScale*>(scale_);
      // ANIMATED, not stepped: the wheel sets a target and the shell's zoom pump glides the shared
      // axis to it, anchored here. A notched wheel glides through each 15% instead of jumping it.
      mutableScale->zoomToward(factor, event->position().x());
      emit scaleChanged();
      event->accept();
      return;
    }
    const double before = pixelsPerTick();
    const double anchorX = event->position().x();
    const std::int32_t anchorTick = tickForX(static_cast<int>(anchorX));
    zoomBy(factor);
    const double after = pixelsPerTick();
    if (before > 0.0 && after > 0.0) {
      const double tickOffsetAfter = static_cast<double>(anchorTick) * after;
      horizontalScrollBar()->setValue(
          static_cast<int>(std::lround(tickOffsetAfter - (anchorX - originX()))));
    }
    event->accept();
    return;
  }

  // Shift + vertical wheel or native horizontal wheel scrolls horizontally.
  if (event->angleDelta().x() != 0 || ((event->modifiers() & Qt::ShiftModifier) && event->angleDelta().y() != 0)) {
    const int rawDelta =
        event->angleDelta().x() != 0 ? event->angleDelta().x() : event->angleDelta().y();
    if (rawDelta != 0) {
      const int step = std::max(20, horizontalScrollBar()->pageStep() / 8);
      int deltaPx = static_cast<int>(std::lround(static_cast<double>(rawDelta) * static_cast<double>(step) / 120.0));
      if (deltaPx == 0) deltaPx = rawDelta > 0 ? 1 : -1;
      horizontalScrollBar()->setValue(horizontalScrollBar()->value() - deltaPx);
      event->accept();
      return;
    }
  }

  // Vertical scroll: natural sensitivity (1-2 semitone rows per wheel notch)
  const int deltaY = event->angleDelta().y();
  if (deltaY != 0) {
    const int numSteps = deltaY / 120;
    const int step = std::max(1, rowHeight_ * 2);
    verticalScrollBar()->setValue(verticalScrollBar()->value() - numSteps * step);
    event->accept();
    return;
  }

  QAbstractScrollArea::wheelEvent(event);
}

void PianoRollView::resizeEvent(QResizeEvent* event) {
  QAbstractScrollArea::resizeEvent(event);
  invalidateStaticCache();
  // THE LAYOUT ONLY NEEDS REBUILDING WHILE THE SCALE IS STILL UNCHOSEN.
  //
  // The row height used to be `availH / 88`, so every height change needed a rebuild — and the guard here
  // (`pixelsPerTick_ == 0.0`, the fitted zoom) skipped it at every other zoom, which is how the divider move
  // came to rescale the piano. The scale is now chosen once from the first real pane size (`baseRowHeight_`)
  // and the layout no longer depends on the pane's height at all, so a resize only has to rebuild when that
  // first choice has not been made yet, and always has to re-range the scrollbar.
  if (baseRowHeight_ <= 0) {
    hasLayout_ = false;
  }
  updateScrollBars();
  // THE REAL BODY WIDTH, ANNOUNCED. `viewport()->width()` is the only honest source, and it is valid HERE and
  // not when the shell tries to read it: the pane has just been resized, so its viewport holds its final size.
  //
  // THE BODY BEGINS AT `originX()`, not at `metrics::kAxisWidth`: while an earlier pass drew the notation's
  // body from the key edge those two numbers were equal and the difference did not show. With the shared
  // origin back they differ by 180px, and reporting the key width here makes the fitted scale 180px too
  // optimistic — the end of the song then falls off the right edge of a pane that claims it fits.
  const int body = viewport()->width() - originX();
  if (body > 0) reportedBodyWidth_ = body;  // no signal: the caller asks (audit UI-06)
}

// The song's last tick, from the sequence itself rather than from the built layout — so this is
// answerable before the first layout exists, which is what breaks the ordering cycle between
// "how wide is the song" and "lay it out".
double PianoRollView::sequenceLastTick() const {
  if (seq_ == nullptr) return 1.0;
  double maxTick = 0.0;
  for (const auto& track : seq_->tracks) {
    maxTick = std::max(maxTick, static_cast<double>(track.endTick));
  }
  return std::max(1.0, maxTick);
}

// Ticks -> pixels. ONE source: the shared axis when the shell has handed one over, so this pane and the
// arrangement are the same zoom rather than two numbers that happened to agree when they were pushed.
// The old fallback is kept for the window between construction and `setScale`, so the view still works
// standing alone.
void PianoRollView::setVerticalZoom(double factor) {
  const double clamped = std::clamp(factor, 0.4, 6.0);
  if (clamped == verticalZoom_) return;
  verticalZoom_ = clamped;
  // The layout is keyed on the row height, so it is rebuilt rather than merely repainted: `hasLayout_` is
  // what the paint path checks, and a row height that changed without it would draw the old rows at the new
  // height and put the key column out of step with the notes it names.
  hasLayout_ = false;
  invalidateStaticCache();
  updateScrollBars();
  if (vZoomWidget_ != nullptr) vZoomWidget_->update();
  viewport()->update();
}

double PianoRollView::layoutPixelsPerTick() const {
  // From the layout's own numbers, so a stale layout cannot report the scale it was supposed to have.
  if (layout_.rollWidth > 1 && layout_.lastTick > 0) {
    return static_cast<double>(layout_.rollWidth) / static_cast<double>(layout_.lastTick);
  }
  return 0.0;
}

double PianoRollView::axisPixelsPerTick() const {
  // WHAT THE CORE WAS HANDED. options.pixelsPerTick is used verbatim by uildPianoRollLayout, so this
  // is exactly the scale the notes and grid are drawn at when an axis exists.
  return scale_ != nullptr ? scale_->pixelsPerTick() : effectivePixelsPerTick();
}

double PianoRollView::axisTickSpan() const {
  return scale_ != nullptr ? static_cast<double>(scale_->span()) : sequenceLastTick();
}

int PianoRollView::xForTickZero() const {
  // The layout puts tick 0 at `marginLeft + 0*scale`, and the view draws the body at `originX - scrollX`.
  // So tick 0 lands at `originX - scrollX + marginLeft`. Reading the margin from the layout rather than
  // assuming it keeps this honest if the core's margin changes.
  const int scroll = horizontalScrollBar() == nullptr ? 0 : horizontalScrollBar()->value();
  return originX() - scroll;
}

double PianoRollView::effectivePixelsPerTick() const {
  // THE SHARED AXIS WINS, ALWAYS, WHEN THERE IS ONE.
  //
  // This used to answer from `layout_` — the layout that `rebuildLayout` is ABOUT TO REPLACE. The first build
  // was therefore correct and EVERY build after it copied the previous scale, so the pane could never follow
  // a zoom: it reported the new scale while holding rows and notes computed at the old one. After a 4x zoom
  // the report read `rollTold=0.200000 rollLaidOut=0.049906`, and nothing else in the app could see it.
  //
  // The layout-derived value is kept as the FALLBACK for a pane standing alone with no axis, which is the
  // case it was written for. `layoutPixelsPerTick` reports the measurement; this reports the INTENT.
  if (scale_ != nullptr) return scale_->pixelsPerTick();
  return layoutPixelsPerTick();
}

double PianoRollView::pixelsPerTick() const {
  if (scale_ != nullptr) return scale_->pixelsPerTick();
  const int availW = std::max(80, viewport()->width() - originX());
  if (pixelsPerTick_ > 0.0) return pixelsPerTick_;
  return static_cast<double>(availW) / sequenceLastTick();
}

void PianoRollView::setScalePixelsPerTick(double newPpt) {
  if (scale_ != nullptr) {
    auto* mutableScale = const_cast<TimelineScale*>(scale_);
    if (mutableScale != nullptr) {
      mutableScale->setPixelsPerTick(newPpt);
      applyScale();
      emit scaleChanged();
      return;
    }
  }
  setZoom(newPpt);
}

void PianoRollView::setScale(const TimelineScale* scale) {
  scale_ = scale;
  if (scale_ != nullptr && horizontalScrollBar() != nullptr && !scaleScrollConnected_) {
    // Scrolling this pane moves the SHARED axis once; never stack duplicate connections across applyScale refreshes.
    scaleScrollConnected_ = true;
    connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
      auto* mutableScale = const_cast<TimelineScale*>(scale_);
      if (mutableScale == nullptr) return;
      const std::int32_t before = mutableScale->scrollX();
      mutableScale->setScrollX(value);
      const std::int32_t after = mutableScale->scrollX();
      if (after != value && horizontalScrollBar() != nullptr) {
        const QSignalBlocker block(horizontalScrollBar());
        horizontalScrollBar()->setValue(after);
      }
      if (after == before) return;
      emit scaleChanged();
    });
  }
  applyScale();
}

void PianoRollView::applyScale() {
  // The static cache is keyed on scroll and scale, whereas buildPianoRollLayout() only depends on
  // pixelsPerTick() — skip rebuilding the note/measure layout on pure horizontal scroll.
  pixelsPerTick_ = 0.0;
  const double pptNow = pixelsPerTick();
  if (!hasLayout_ || std::abs(pptNow - layoutBuiltPpt_) > 1e-12) {
    hasLayout_ = false;
    layoutBuiltPpt_ = 0.0;
  }
  invalidateStaticCache();
  updateScrollBars();
  if (hZoomWidget_ != nullptr) hZoomWidget_->update();
  viewport()->update();
  emit horizontalScrollMetricsChanged();
}

int PianoRollView::axisWidth() const {
  // THE PITCH AXIS IS NOT THE TIMELINE'S ORIGIN, and conflating the two was a real defect: the axis column
  // is a keyboard, so its width is set by how wide a key needs to be, while the timeline's origin is the much
  // wider gutter the arrangement's one-line track rows need. Making this return the origin drew 236px-wide
  // keys and swallowed the pane. The keys are drawn at the left of the origin with the space between them
  // filled as part of the column, which is what `paintKeyColumn` does — and that space is the "blank space
  // before bar 1" the user accepted in exchange for the two panes' bars lining up.
  return metrics::kAxisWidth;
}

int PianoRollView::originX() const {
  // THE ONE TIMELINE ORIGIN, SHARED WITH THE ARRANGEMENT AND THE RACK.
  //
  // The user's words for this round: "the timeline pane and the sequencer pane bars need to align with each
  // other. If that means having a bit of blank space before bar 1 then that will be fine." So the notation
  // draws its body exactly where the other two panes draw theirs, the keyboard keeps its 56px width at the
  // far left, and the strip between the keys and bar 1 is left blank.
  //
  // An earlier pass in this same round moved this to the key edge (56) so the divider hugged the keyboard.
  // That put every note 180px to the LEFT of the region describing it in the arrangement above, so the two
  // panes read as two different songs — which is what the user reported. The shared origin is the whole
  // point of the shared axis; the blank strip is the price they explicitly accepted.
  const int shared = scale_ == nullptr ? kTimelineOrigin : scale_->originX();
  return shared > 0 ? shared : kTimelineOrigin;
}

void PianoRollView::rebuildLayout() {
  trackVolumePoints_.clear();
  trackVolumeLoaded_.clear();
  if (seq_ == nullptr) {
    hasLayout_ = false;
    return;
  }

  const int availH = std::max(60, viewport()->height());

  // THE WHOLE PITCH RANGE IS SHOWN, ALWAYS.
  //
  // This was `clamp(availH / 72, 4, 22)` — a fixed six octaves whether the song uses them or not — and
  // the combination of that clamp with the layout's own height is what produced the user's report. On
  // 101 The Prelude the range is 63 semitones, so at the 4px floor the notation's content is 441px tall
  // in a 174px pane: the vertical scroll range became 0..267, the pane opened at scroll 0, and scroll 0
  // is the TOP of the range — which this song does not use. The keys and the rows were all drawn, a whole
  // pane-height below the visible area. From outside that is indistinguishable from a blank column, and
  // it is exactly what "the left side of the piano roll is broken" describes.
  //
  // So the rows are scaled to FIT: the divisor is the song's own span rather than a fixed 72. A 2px row
  // is still a legible pitch position and 22px is as tall as a semitone ever needs to be, so the clamps
  // only guard the extremes. Nothing ends up scrolled out of view, which means there is no scroll offset
  // between the key labels and the rows they name — the one failure this column must not have.
  //
  // THE SPAN IS MEASURED FROM THE SEQUENCE, NOT FROM `layout_`. `layout_` is the PREVIOUS build at this
  // point — it is assigned below — so on the first paint it holds an empty range, the divisor came out as
  // 1, the clamp pinned the row height at its 22px maximum, and all 63 rows were culled by the axis
  // painter's `y > h` test. That is the bug this whole column was hiding behind: a row height computed
  // from a layout that had not been built yet. The sequence is the only thing here that is always current.
  // THE ROW HEIGHT IS FITTED TO THE TRACK THAT IS DRAWN, not to every track in the song.
  //
  // This is the defect behind "the note previews are so odd". The range was accumulated over `seq_->tracks` -
  // all sixteen - while the painter draws only `selectedTrack_`. For Honeybee Manor that measured
  // `keyLow=19 keyHigh=81`: sixty-three semitones, so `availH / keySpan` gave a 5px row where the selected
  // track's own span (keys 49..56, eight semitones) deserves about 30px. The notes were drawn in the correct
  // order and the correct rows, at roughly a fifth of the size they should have been - which is exactly what
  // "lower to high" / "odd" looks like when you are reading five-pixel blocks.
  //
  // THE ROWS COVER THE WHOLE KEYBOARD — A0 (21) TO C8 (108), THE SAME 88 KEYS THE ON-SCREEN KEYBOARD SHOWS.
  //
  // The user: "it only spans the amount of notes from top to bottom for whatever is the highest and lowest
  // notes instead of giving the user the length of the full keyboard." The rows used to be fitted to the
  // pitch span of the notes that were drawn, which was itself a fix for an earlier defect ("the note
  // previews are so odd": the span was measured over every track and the rows came out at a fifth of the
  // size they deserved). Both were symptoms of the same mistake — letting the NOTES decide the AXIS. They
  // do not: a keyboard is a fixed thing, and a pitch belongs at one place on the screen whichever track is
  // selected. What the notes decide is which rows light up.
  //
  // So the divisor is the whole piano, and a narrow track (Tifa's flute spans keys 59..78) is drawn
  // correctly small inside a full-size keyboard rather than stretched to fill the pane. The vertical zoom
  // buttons are how a user enlarges it; the pane scrolls, so nothing is unreachable.
  const int keySpan = akseq::view::kPianoLastKey - akseq::view::kPianoFirstKey + 1;  // 88
  // THE BASE ROW HEIGHT IS CHOSEN ONCE, FROM THE FIRST REAL PANE SIZE, AND THEN HELD.
  //
  // It used to be recomputed as `availH / 88` on every build, which made the piano's VERTICAL SCALE a function
  // of how tall the pane happened to be: dragging the splitter that separates the notation from the effect
  // rack rescaled the whole keyboard, and every note with it. The user: "moving that divider should not
  // vertically scale, I think at one point I noticed it was."
  //
  // So the fit happens ONCE — at the first size that is a real pane rather than a not-yet-laid-out widget —
  // and from then on the scale belongs to `verticalZoom_`, which is the control that means "make the rows
  // taller". A pane that becomes too short for the keyboard scrolls instead of squeezing it, and one that
  // becomes taller simply has room to spare.
  if (baseRowHeight_ <= 0 && availH >= 200) {
    baseRowHeight_ = std::clamp(availH / keySpan, 2, 22);
  }
  const int baseRowH = baseRowHeight_ > 0 ? baseRowHeight_ : 5;
  // THE USER'S VERTICAL ZOOM, on top of that scale. A row height that changed without `hasLayout_` being
  // cleared would draw the old rows at the new height and put the key column out of step with the notes.
  //
  // THE 8px FLOOR IS THE MAXIMUM ZOOM-OUT, same rule as the arrangement's: "a maximum zoomout ... so there
  // isn't too much on screen." Below 8px a key's black/white pattern and its note stop being readable and
  // all 88 rows cram into a corner of the pane; the pane scrolls instead of squeezing.
  const int rowH = std::clamp(static_cast<int>(std::lround(baseRowH * verticalZoom_)), 8, 60);

  akseq::view::PianoRollOptions options;
  options.title = title_.toStdString();
  // THE ROLL DRAWS ON THE SHARED AXIS.
  //
  // This pane used to derive its zoom from its own width — the core turns `targetWidth` into
  // `ticksToPixels = rollWidth / lastTick` — so it fit the song to itself and drew at its own scale. The
  // user asked for "the sequencer timeline and the piano roll panes are in sync", and that has to hold for
  // the notes and bar lines, not only for the origins; `aligned=PASS` compared origins and stayed green
  // while the two panes differed by 17x.
  //
  // Passing a WIDTH cannot fix it, which was tried twice and failed twice: the scale comes out as
  // `width / lastTick` and `lastTick` is the sequence's span, NOT the axis's — the axis counts unrolled
  // loops and the layout does not (measured 9598 against 11520), so no width makes the two agree. So the
  // scale is stated directly and the core uses it exactly.
  const double axisPpt = effectivePixelsPerTick();
  options.pixelsPerTick = (scale_ != nullptr && axisPpt > 0.0) ? axisPpt : 0.0;
  options.targetHeight = static_cast<double>(availH);
  options.minRowHeight = static_cast<double>(rowH);
  options.maxRowHeight = static_cast<double>(rowH);
  // AND THE RANGE IS STATED, NOT DERIVED. Without this the core falls back to the span of the notes it was
  // handed, which is exactly the "only spans the notes" behaviour being fixed here.
  options.keyLowOverride = akseq::view::kPianoFirstKey;
  options.keyHighOverride = akseq::view::kPianoLastKey;
  options.showTrackLabels = false;  // the arrangement pane carries the track legend, not the roll
  // THE LAYOUT IS BUILT FOR THE SELECTED TRACK, and this is what makes the pane match the timeline.
  //
  // The painter has always filtered to selectedTrack_, but the LAYOUT was computed over every track - so
  // keyLow/keyHigh came from all sixteen and the rows were sized for a range the pane never draws. Measured
  // for a track spanning keys 49..56: keyLow=19 keyHigh=81 rowHeight=5, where the real span deserves ~30px
  // rows. The notes were in the right place at a fifth of the size, which reads as the notation being wrong.
  //
  // -1 keeps every track, which is what the standalone SVG export wants and what this pane means when nothing is
  // selected.
  options.track = selectedTrack_;
  options.showGrid = true;

  layout_ = akseq::view::buildPianoRollLayout(*seq_, options);
  rowHeight_ = std::max(1, layout_.rowHeight);

  // THE ROWS ARE RE-ANCHORED TO ZERO, AND THIS IS NOT COSMETIC.
  //
  // `buildPianoRollLayout` is the standalone SVG renderer's geometry, and it reserves `kMarginTop` (54px)
  // above the first pitch row for a title and a subtitle. This view has a seek ruler there instead and no
  // title, so it uses the row and grid offsets as-is — which put the whole pitch column 54px lower than
  // the pane it lives in. Measured: the first row landed at device y 500 in a 174-logical-pixel viewport
  // and the last eight rows were clipped off the bottom, so the column read as a thin stack of stripes at
  // the very bottom of the pane. That is the whole of "the left side of the piano roll is broken".
  //
  // Shifting every row so the lowest pitch sits at zero costs one pass and makes the geometry independent
  // of a margin this view does not draw.
  if (!layout_.rows.empty()) {
    int top = layout_.rows.front().y;
    for (const auto& row : layout_.rows) top = std::min(top, row.y);
    if (top != 0) {
      for (auto& row : layout_.rows) row.y -= top;
      // THE NOTES MOVE WITH THE ROWS, and leaving them behind was a defect.
      //
      // `buildPianoRollLayout` puts both at `kMarginTop + (keyHigh - key) * rowHeight` (core, line 130), so
      // re-anchoring only the rows drew every note `kMarginTop` — 54px, two and a half rows at the fitted
      // row height — BELOW the key it belongs to. The keys, the horizontal grid lines and the rows all moved
      // up together; the notes did not, which reads from outside as "the notes do not line up with the
      // keyboard".
      //
      // The Win32 shell this view is ported from subtracts `marginTop` from BOTH — the rows at
      // `app/main.cpp` line 6641, the notes through `noteScreenY` (line 937) — so this is the port catching
      // up with the reference rather than a new convention. Hit-testing is unaffected by construction:
      // `noteBoxFor` is the one source of both the drawn rectangle and the click target.
      for (auto& note : layout_.notes) note.y -= top;
      for (auto& entry : layout_.legend) entry.y -= top;
    }
  }
  hasLayout_ = true;
  layoutBuiltPpt_ = pixelsPerTick();

  // The meter, for the snap ladder. Read from the sequence's own 0xFD events, which is where the
  // arrangement layout reads it too — one derivation, so the ruler and the snap cannot disagree.
  meterTicksPerBeat_ = 0;
  meterBeatsPerMeasure_ = 0;

  // The measure ruler's numbers, AND the metre the snap ladder uses, from ONE call.
  //
  // `buildSongLayout` is the function that reads the sequence's own 0xFE bar markers — which carry
  // absolute bar numbers, so they are READ rather than counted — and synthesises them from the declared
  // metre when a song declares none. The arrangement pane's ruler already shows exactly these, so the
  // two rulers cannot disagree about where bar 5 is, and the metre cannot disagree with either. The row
  // height here is 1 because only the three scalars and the mark list are being taken.
  {
    akseq::view::SongLayoutOptions measureOptions;
    measureOptions.rowHeight = 1;
    measureOptions.rowGap = 0;
    measureOptions.rulerHeight = 0;
    measureOptions.blockWidth = 1;
    measureOptions.blockInset = 0;
    const akseq::view::SongLayout measureLayout =
        akseq::view::buildSongLayout(*seq_, measureOptions);
    measures_ = measureLayout.measures;
    meterTicksPerBeat_ = measureLayout.firstTicksPerBeat;
    meterBeatsPerMeasure_ = measureLayout.firstBeatsPerMeasure;
  }

  invalidateStaticCache();  // a new layout means a new static layer

  // The core lays out notes at a scale of its own choosing; the view owns zoom, so the paint maps
  // tick -> x with pixelsPerTick() and uses the layout for the pitch axis, rows and grid only. Both
  // are linear in the tick, so they agree wherever both are defined.
  updateScrollBars();
}

void PianoRollView::paintKeyColumn(QPainter& p, int bodyY, int rowH) {
  // THE COLUMN IS THE KEYBOARD ONLY — `dividerX()`, NOT `originX()`.
  //
  // This is the bug that made the last attempt look like nothing had changed: the pitch rows were changed to
  // start at the divider, and then this function painted a FLAT `paneBg` rectangle from 0 to `originX()`
  // (236) over them, so the strip between the keyboard and bar 1 came out unstriped again and the edge at 236
  // still read as the boundary of the grid. Two screenshots were byte-identical and said so.
  const int w = dividerX();
  const int h = viewport()->height();

  const int rh = rulerHeight();
  p.save();
  p.setClipRect(0, rh, w, h - rh);
  // THREE SEPARATE THINGS, AND KEEPING THEM SEPARATE IS THE WHOLE POINT:
  //
  //   1. THE KEYBOARD is `kPitchKeyWidth` (56px) at the far left, as the user wants it — "I would like the
  //      keyboard not to fill". This column is exactly that wide, so the pitch grid to its right is not
  //      covered by it.
  //   2. THE DIVIDER is the line at the keyboard's right edge — the left edge of the grid pattern, which is
  //      what the user calls the divider. Drawn 2px in `borderStrong` so it READS as one; the 1px `border`
  //      version was measurably there and still could not be seen.
  //   3. THE ORIGIN stays on the SHARED timeline origin (236), so the NOTES and the BAR LINES keep the x the
  //      arrangement above uses: "we just can't have the notation shift over just because we moved the
  //      divider". The grid pattern starts at the divider; the music does not.
  p.fillRect(QRect(0, rh, w, h - rh), theme_.paneBg);
  // The keys sit in their own strip, on a slightly raised surface so the keyboard reads as a keyboard.
  p.fillRect(QRect(0, rh, kPitchKeyWidth, h - rh), theme_.panelBg);

  // A PIANO KEYBOARD, NOT A LIST OF LABELS.
  //
  // What was here drew a "C0" caption on each C row and nothing on the other eleven semitones, and the
  // caption was suppressed below a 6px row, so the column read as empty. But the user asked for the
  // column to LOOK like a piano roll so the note being played is identifiable: a keyboard is a shape,
  // and the shape is what does the work. Every semitone is a band, the naturals light and full width,
  // the accidentals dark and shorter, and the C of each octave carries the octave number. A pitch is
  // then read by position, which is how a musician reads it, and the caption only names the octave.
  //
  // The colours are the theme's own key colours — the ones the on-screen keyboard already uses — so the
  // two surfaces cannot drift apart, and a SOUNDING key is drawn in the theme's accent key colour. That
  // is the other half of the user's request: "so the user knows what note is playing".
  const int keySpanW = kPitchKeyWidth;         // the keyboard's width, NOT the timeline origin
  const int blackWidth = (keySpanW * 5) / 8;   // a black key is shorter than a white one
  for (const auto& row : layout_.rows) {
    const int y = bodyY + row.y;
    if (y + rowH < rh || y > h) continue;
    const int key = row.key;
    const bool isBlack = (key % 12) == 1 || (key % 12) == 3 || (key % 12) == 6 ||
                         (key % 12) == 8 || (key % 12) == 10;
    const bool sounding = std::binary_search(soundingKeys_.begin(), soundingKeys_.end(), key);

    const int faceH = std::max(1, rowH - 1);

    // THE WHITE KEY BED GOES UNDER EVERY ROW, INCLUDING AN ACCIDENTAL'S ROW.
    //
    // This was the whole defect, and it was invisible in the code: `keyBlack` is RGB(24,27,34) and the strip
    // this column is painted on (`panelBg`) is RGB(25,29,37) — within 3 units of each other. With nothing
    // drawn under a black key, the accidental's shortened fill and the bed it sat on were the same colour, so
    // each accidental row read as ONE dark band spanning the full 56px column — measured in a screenshot, a
    // black row was (25,29,37) from x=92 to x=202 with no keyWhite anywhere. "The black keys are extending to
    // the edge of the keyboard when they shouldn't": they were, visually, because the white key they are
    // supposed to be sitting ON was never painted.
    //
    // A black key is only shorter than a white one if the white one is behind it. That is also the order the
    // on-screen keyboard stacks them in ("Then the black keys OVER them — the order a real keyboard is
    // stacked in"), so the two surfaces now agree on how a keybed is built as well as on its colours.
    const QColor bedFace = (!isBlack && sounding) ? theme_.keyWhiteAccent : theme_.keyWhite;
    p.fillRect(QRect(0, y, keySpanW, faceH), bedFace);

    if (isBlack) {
      p.fillRect(QRect(0, y, blackWidth, faceH),
                 sounding ? theme_.keyBlackAccent : theme_.keyBlack);
    }

    // The seam between two keys, and the edge that makes a shortened black key read as sitting ON the
    // white ones rather than merely being narrower. The seam follows the KEY, not the row: a black key's
    // seam is short and the white key's continues to the right of it.
    p.setPen(isBlack ? theme_.keyBlackEdge : theme_.keyWhiteShadow);
    p.drawLine(0, y + faceH, isBlack ? blackWidth : keySpanW, y + faceH);
    if (isBlack) {
      p.setPen(theme_.keyBlackEdge);
      p.drawLine(blackWidth - 1, y, blackWidth - 1, y + faceH);
    }
    // The keyboard's right edge. The DIVIDER is the 2px column drawn after this loop, at the same x.
    p.setPen(theme_.border);
    p.drawLine(keySpanW, y, keySpanW, y + faceH);

    // The octave caption. Every other pitch is placed by the key's own shape, which is why the octave is
    // the only label this column needs — and why it is drawn whenever the row can hold the text.
    //
    // ITS INK IS ALWAYS `keyBlack` NOW. The caption is right-aligned under the black keys' far edge, so it sits
    // on the WHITE key bed whether or not the row is an accidental — the old pen keyed off `isBlack` and would
    // have painted white-on-white the moment a C row was anything but a natural.
    if (row.isOctave && rowH >= 6) {
      p.setPen(theme_.keyBlack);
      p.drawText(QRect(0, y, keySpanW - 5, rowH), Qt::AlignRight | Qt::AlignVCenter,
                 QStringLiteral("C%1").arg(key / 12 - 1));
    }
  }

  // THE DIVIDER: THE KEYBOARD'S RIGHT EDGE, AT THE PANE'S LEFT — AND DELIBERATELY NOT ALIGNED WITH THE
  // TIMELINE'S.
  //
  // The user, three times now: "I do not want the sequencer divider to be aligned with the timeline divider.
  // I want it to be on the left right at the edge of the piano roll. We just can't have the notation shift
  // over just because we moved the divider though."
  //
  // So: the line is at `keySpanW` — the keyboard's edge, 56px — while the ORIGIN stays at 236, which is what
  // keeps every note where the arrangement above it has it. The two dividers are therefore 180px apart BY
  // DESIGN. Two things make that unmistakable rather than a matter of noticing a hairline:
  //
  //   * TWO PIXELS WIDE and in `borderStrong`, because the 1px `border` version of exactly this geometry was
  //     measurably present and still read as wrong — the x was verified in the pixels and the line was still
  //     too faint to be the pane's boundary;
  //   * FROM THE VERY TOP (`y = 0`), through the ruler, not only below it, so it reads as the edge of a
  //     COLUMN rather than as a line that happens to start somewhere in the pitch area.
  //
  // NOT OFFSET BY THE HORIZONTAL SCROLL. The keyboard is fixed at this width and the body is clipped to start
  // at `originX()`, so the divider holds its place while the song scrolls under the notes to its right. It
  // used to be drawn at `w - 1 - scrollX`, which walked off the left of the pane on the first scroll.
  p.fillRect(QRect(keySpanW, 0, 2, h), theme_.borderStrong);
  p.restore();
}

void PianoRollView::updateScrollBars() {
  if (seq_ == nullptr) return;

  if (scale_ != nullptr) {
    const int maxScroll = scale_->maxScrollX();
    const int availW = std::max(80, scale_->fitSpan());
    const QSignalBlocker block(horizontalScrollBar());
    horizontalScrollBar()->setRange(0, maxScroll);
    horizontalScrollBar()->setPageStep(availW);
    horizontalScrollBar()->setSingleStep(std::max(1, availW / 12));
    if (horizontalScrollBar()->value() != scale_->scrollX()) {
      horizontalScrollBar()->setValue(scale_->scrollX());
    }
  } else {
    const int availW = std::max(80, viewport()->width() - originX());
    const double ppt = pixelsPerTick();
    const int contentW = static_cast<int>(sequenceLastTick() * ppt) + metrics::kPad * 2;
    const QSignalBlocker block(horizontalScrollBar());
    horizontalScrollBar()->setRange(0, std::max(0, contentW - availW));
    horizontalScrollBar()->setPageStep(availW);
    horizontalScrollBar()->setSingleStep(std::max(1, availW / 12));
  }

  // WHAT IS ACTUALLY DRAWN, NOT `layout_.height`.
  //
  // `layout_.height` is the core's SVG PAGE height: `marginTop + rollHeight + marginBottom` — 54px of title
  // space at the top and 78px of legend space at the bottom, neither of which this view draws (it re-anchors
  // every row to zero and has no title). Using it gave the scrollbar 132px of range in which nothing exists,
  // so the pane could be scrolled into empty space with the bottom of the keyboard pushed off the top — part
  // of the user's "part of the keyboard disappear". The range is now exactly the ruler plus the rows.
  const int drawnRows = static_cast<int>(layout_.rows.size());
  const int contentH = rulerHeight() + std::max(1, drawnRows * rowHeight_);
  const int availH = std::max(1, viewport()->height());
  verticalScrollBar()->setRange(0, std::max(0, contentH - availH));
  verticalScrollBar()->setPageStep(availH);
  verticalScrollBar()->setSingleStep(std::max(1, rowHeight_));
  emit horizontalScrollMetricsChanged();
}

void PianoRollView::invalidateStaticCache() {
  cacheSeq_ = nullptr;
  cacheReused_ = false;
}

std::string PianoRollView::noteOrderReport() const {
  if (!hasLayout_ || layout_.notes.empty()) return "noteOrder: no layout yet";
  std::string out = "noteOrder: keyLow=" + std::to_string(layout_.keyLow) + " keyHigh=" +
                    std::to_string(layout_.keyHigh) + " rowHeight=" + std::to_string(rowHeight_);
  // The FIRST notes in layout order, which is tick order: each one's key and the y of its rectangle.
  // THE SAME FILTER THE PAINTER USES. Reading layout_.notes unfiltered reported every track at once, which
  // made a correct pane look wrong - the first eight entries were the lowest-numbered tracks, not the selected
  // one. The report must describe what is DRAWN, so it applies the painter's own selection test.
  std::vector<const akseq::view::NoteRect*> drawn;
  for (const auto& note : layout_.notes) {
    if (selectedTrack_ >= 0 && static_cast<int>(note.track) != selectedTrack_) continue;
    drawn.push_back(&note);
  }
  out += " selectedTrack=" + std::to_string(selectedTrack_) + " drawn=" + std::to_string(drawn.size());

  // ---- THE SLUR FIGURE, AS A NUMBER ------------------------------------------------------------------
  //
  // The user's request has a display half ("all the notes should change colour ... overlapping the previous
  // note"), and the only way this report can speak to it is by counting the figure it draws. It earns its
  // place because the notation is the one pane a screenshot cannot settle alone: the notes of a mid-range
  // track sit BELOW the pane's default vertical scroll, so a correct pane screenshots as an empty grid
  // (measured, and the reason the shots for this round needed `zoomPianoRollV=0.30`), and the debug seam
  // wedges on this exact page (docs/53 s8.4) so `akseq_ui_state` cannot be asked. `--report` can.
  //
  // What the numbers mean: `inSlur` is the set that changes colour; `slurredInto` is the set that carries an
  // arc (`0xCC` spans, FF6's converted runs and FF7's own slurs); `heldInto` is the TIE continuations, which
  // is FF5's slur form and has no arc because a tie has no Onset to bend. A track with no slur reads 0/0/0.
  {
    std::size_t inSlur = 0, slurredInto = 0, heldInto = 0;
    for (const akseq::view::NoteRect* note : drawn) {
      if (note->inSlur) ++inSlur;
      if (note->slurredInto) ++slurredInto;
      if (note->heldInto) ++heldInto;
    }
    out += " | slur figure: inSlur=" + std::to_string(inSlur) +
           " slurredInto=" + std::to_string(slurredInto) + " heldInto=" + std::to_string(heldInto) +
           (slurredInto > 0 ? " -> arcs are drawn for those notes"
                            : (heldInto > 0 ? " -> held notes only: FF5's tie form, no Onset to bend"
                                            : " -> no slur in the drawn track"));
  }
  const std::size_t n = std::min<std::size_t>(drawn.size(), 8);
  out += " | first " + std::to_string(n) + ":";
  for (std::size_t i = 0; i < n; ++i) {
    const akseq::view::NoteRect& note = *drawn[i];
    const NoteBox box = noteBoxFor(note);
    out += " (t" + std::to_string(note.tick) + " k" + std::to_string(note.key) + " y" +
           std::to_string(box.rect.y()) + ")";
  }
  // THE VERDICT. A descending key sequence must have ASCENDING y, because higher pitch is drawn higher on the
  // screen and y grows downwards. This is what settles "the notation is inverted" as a measurement.
  if (n >= 2) {
    const int k0 = static_cast<int>(drawn[0]->key);
    const int k1 = static_cast<int>(drawn[1]->key);
    const int y0 = noteBoxFor(*drawn[0]).rect.y();
    const int y1 = noteBoxFor(*drawn[1]).rect.y();
    const bool ok = (k0 > k1) ? (y0 < y1) : (k0 < k1 ? (y0 > y1) : true);
    out += ok ? " -> CONSISTENT: higher pitch drawn higher"
              : " -> INVERTED: higher pitch drawn LOWER";
  }

  // WHICH ROW EACH NOTE IS DRAWN IN, and whether that is the row of the key it plays.
  //
  // The order check above proves the notes are SORTED by pitch; it cannot see a note drawn in the wrong row,
  // which is exactly what an off-by-one in the layout's y produces — the notes come out in the right order and
  // every one of them sits a semitone away from the key it belongs to. So this compares each note against the
  // row band the keyboard draws that key's face in, in the LAYOUT's own coordinates: no scroll offset and no
  // viewport, so the answer does not depend on whether a paint has happened yet.
  {
    const auto rowYFor = [this](int key) -> int {
      for (const auto& row : layout_.rows) {
        if (row.key == key) return row.y;
      }
      return -1;
    };
    std::size_t inRow = 0;
    std::size_t checked = 0;
    for (const akseq::view::NoteRect* note : drawn) {
      const int rowY = rowYFor(static_cast<int>(note->key));
      if (rowY < 0) continue;
      ++checked;
      if (note->y >= rowY && note->y < rowY + rowHeight_) ++inRow;
    }
    out += " | rows: " + std::to_string(inRow) + "/" + std::to_string(checked) + " notes inside their row";
    if (checked > 0) {
      out += (inRow == checked)
                 ? " -> ALIGNED: every note is drawn in the row of the key it plays"
                 : " -> MISALIGNED: a note is drawn in another key's row";
    }
  }
  out += " | " + bendFigureReport();
  return out;
}

PianoRollView::NoteBox PianoRollView::noteBoxFor(const akseq::view::NoteRect& note) const {
  NoteBox box;
  if (!hasLayout_ || cacheRect_.isEmpty()) return box;

  const int bodyX = originX() - cacheScrollX_;
  const int bodyY = rulerHeight() - cacheScrollY_;

  // THE LAYOUT'S OWN X, re-based on the widget body.
  //
  // `note.x` includes the core's `kMarginLeft` because the core lays out an SVG page; a widget has no page
  // and positions its own body at `originX`. Subtracting the margin here puts the rectangle where the note
  // is drawn. Leaving it in put every note's clickable rectangle 58px to the right of the note, which is
  // why clicking a note selected empty space and clicking empty space highlighted a note.
  // THE BODY STARTS AT THE DIVIDER, NOT AT THE TIMELINE ORIGIN.
  //
  // The notes are still POSITIONED by the timeline origin (`xForTick` uses `originX()`), so nothing about the
  // music moved. What changed is where a note stops being DRAWN: the visible body now begins at the divider,
  // because the grid pattern does. Masking them at `originX()` is what the user saw — "when notes scroll left
  // they don't continue to display, they disappear or masked": a note that had scrolled past bar 1 vanished
  // at bar 1 even though the strip to its left is grid, and the note was still partly on screen.
  const int x = bodyX + note.x - layout_.marginLeft;
  const int y = bodyY + note.y;
  const int w = std::max(2, note.w);
  const int noteH = std::max(2, rowHeight_ - 1);

  box.rect = QRect(x, y, std::min(w, cacheRect_.width() - dividerX()), noteH);
  // WHAT THE NOTE ACTUALLY PAINTS, WHICH IS NOT ALWAYS ITS OWN ROW.
  //
  // A note with pitch slides is filled as a bent band (see `noteShapePath`), and the band can run many
  // semitone rows above or below the row the note started in. The cull below must ask about THAT extent:
  // when the user scrolls to follow a bend, the note's original row is the first thing to leave the pane,
  // and a cull that looked only at the rectangle hid the whole note while the bend it came to see was
  // still crossing the visible area — the report this fixes (2026-11-11): "notes ... don't stay on
  // screen if they bend so far that the user has to scroll, they disappear."
  QRect drawn = box.rect;
  if (note.slurredInto) drawn.setLeft(drawn.left() - kSlurOverlapPx);  // the filled overlap is painted
  box.bounds = noteDrawnBounds(drawn, note);
  box.visible = box.bounds.right() >= dividerX() && box.bounds.left() <= cacheRect_.width() &&
                box.bounds.bottom() >= rulerHeight() && box.bounds.top() <= cacheRect_.height();
  return box;
}

// ---- THE PITCH SLIDE BEND: the note's body follows the pitch it is bent to -------------------------
//
// A pitch slide moves the SOUNDING VOICE: the note is not re-attacked, its pitch glides to a signed
// semitone offset over a length in ticks, holds there, and glides again if another slide follows. A
// straight bar would say the pitch held, which is the one thing it did not do — the user: "it would
// actually be very cool if we have the notes bend down to where the pitch goes."
//
// So the note is drawn as a closed contour, not a rectangle: the top edge holds, glides to the target
// row, holds, glides again, and the bottom edge is that same shape one note-height lower. ONE ROW is
// one semitone (`rowHeight_`), which is why the target y is `r.top() - semitones * rowHeight_` and why
// this needs no second scale: the bend lands on exactly the row the destination key is drawn in.
//
// THE TOP EDGE IS THE ONE DEFINITION OF THAT ARITHMETIC. The body that is filled, the bounds the cull
// tests and the shape a click asks are all derived from this line (or from the closed polygon built on
// it), so a bent note cannot be painted at one place and respond at another.
QPolygonF PianoRollView::noteTopEdge(const QRect& r, const akseq::view::NoteRect& note) const {
  const int left = r.left();
  const int right = std::max(r.right(), left);
  QPolygonF contour;
  contour << QPointF(left, r.top());
  int pitchY = r.top();  // where the pitch currently sits
  int prevX = left;
  for (const akseq::view::NoteRect::PitchSlidePoint& s : note.pitchSlides) {
    const int xs = std::clamp(xForTick(s.tick), left, right);
    const int xe = std::clamp(xForTick(s.tick + std::max<std::uint32_t>(s.length, 1)), left, right);
    if (xe <= prevX) continue;  // already behind the cursor: this glide is not visible
    const int glideY = r.top() - s.semitones * rowHeight_;
    // Hold the current pitch until the glide begins, then ramp to the new one.
    contour << QPointF(xs, pitchY);
    contour << QPointF(xe, glideY);
    pitchY = glideY;
    prevX = xe;
    if (prevX >= right) break;
  }
  contour << QPointF(right, pitchY);
  return contour;
}

QRect PianoRollView::noteDrawnBounds(const QRect& r, const akseq::view::NoteRect& note) const {
  // AN ORDINARY NOTE IS ITS RECTANGLE. Nothing about a note without slides changes.
  if (!noteIsBent(note)) return r;
  // The body is the top edge with the note's own thickness below it. The edge is a polyline, so its
  // extremes are its own vertices — no sampling — and the body's lowest pixel is the lowest vertex plus
  // one note height. `toAlignedRect` rounds OUTWARD, which is the safe direction for a cull test.
  QRectF bounds = noteTopEdge(r, note).boundingRect();
  bounds.setHeight(bounds.height() + std::max(1, r.height()));
  return bounds.toAlignedRect();
}

bool PianoRollView::noteShapeContains(const QRect& r, const akseq::view::NoteRect& note,
                                      const QPoint& pos) const {
  // A STRAIGHT NOTE KEEPS ITS RECTANGLE TEST, so nothing about an ordinary note's click changes.
  if (!noteIsBent(note)) return r.contains(pos);
  return noteShapePath(r, note).contains(QPointF(pos));
}

bool PianoRollView::noteShapeIntersectsRect(const QRect& r, const akseq::view::NoteRect& note,
                                            const QRect& test) const {
  if (!noteIsBent(note)) return test.intersects(r);
  return noteShapePath(r, note).intersects(QRectF(test));
}

QPoint PianoRollView::noteInteriorPoint(const QRect& r, const akseq::view::NoteRect& note) const {
  // A straight note's centre is on the note; a bent note's centre is on the ROW the note started in,
  // which the bend may have left long ago. So the bent case answers from the drawn edge itself: the
  // edge's y at the centre x, plus half a note height, is inside the band by construction.
  if (!noteIsBent(note)) return r.center();
  const QPolygonF edge = noteTopEdge(r, note);
  const int x = std::clamp(r.center().x(), r.left(), std::max(r.left(), r.right() - 1));
  qreal topY = edge.front().y();
  for (int i = 1; i < edge.size(); ++i) {
    const QPointF a = edge.at(i - 1);
    const QPointF b = edge.at(i);
    const qreal lo = std::min(a.x(), b.x());
    const qreal hi = std::max(a.x(), b.x());
    if (x < lo || x > hi) continue;
    if (hi - lo < 1.0) {
      topY = std::min(a.y(), b.y());  // a vertical step: the band starts at its highest point
    } else {
      topY = a.y() + (b.y() - a.y()) * (static_cast<qreal>(x) - a.x()) / (b.x() - a.x());
    }
    break;
  }
  return QPoint(x, static_cast<int>(std::lround(topY)) + std::max(1, r.height() / 2));
}

QPainterPath PianoRollView::noteShapePath(const QRect& r,
                                          const akseq::view::NoteRect& note) const {
  QPainterPath path;
  // AN ORDINARY NOTE IS ITS RECTANGLE. Nothing about a note without slides changes.
  if (!noteIsBent(note)) {
    path.addRect(r);
    return path;
  }

  const QPolygonF contour = noteTopEdge(r, note);
  // The bottom edge is the same contour one note-height lower, walked back the other way, and the two
  // together are one closed polygon — so the block keeps the note's own thickness along its whole bend
  // instead of tapering to a line.
  QPolygonF closed = contour;
  for (int i = contour.size() - 1; i >= 0; --i) {
    closed << QPointF(contour[i].x(), contour[i].y() + std::max(1, r.height()));
  }
  path.addPolygon(closed);  // addPolygon closes it
  return path;
}

// THE TWO PIANO-ROLL BEND BUGS THE USER REPORTED (2026-11-11), AS PASS/FAIL NUMBERS.
//
//   1. "notes ... don't stay on screen if they bend so far that the user has to scroll, they disappear."
//      The pane culled a note against the row rectangle it STARTS in. When a bend runs far enough that the
//      user scrolls to follow it, that row leaves the pane first, and the whole note vanished while the
//      bent body was still crossing the visible area. This puts the note's row two pixels outside the
//      pane — a state the user reaches by scrolling a few pixels past the note — and asserts the note is
//      STILL considered drawn because its BODY is inside. On the buggy build `NoteBox::visible` is false
//      here, so the line reads FAIL.
//
//   2. "There's an invisible straight note during its note length instead of the bent note object ... if I
//      try clicking and interacting with the bend, it technically creates a new note."
//      The press tested the row rectangle, so a click on the bend fell through to empty grid. This finds a
//      point on the DRAWN band that is NOT in the row rectangle, and asserts the shape's own hit test
//      accepts it (the press path calls exactly that function). On the buggy build the point is not a
//      rectangle hit, and the line reads FAIL.
//
// `not measured` is reported, never a pass, when the loaded song has no pitch-slide note. The measurement
// is fixture-free in its arithmetic but needs a bent note to be about, so a song with no slides prints
// bent=0. tools/render_pane.ps1 prints this line (it calls noteOrderReport() after the real paint path has
// laid the pane out); a bare `--report` can run before the notation has a layout, and says so.
std::string PianoRollView::bendFigureReport() const {
  if (seq_ == nullptr) return "bend figure: no song - not measured";
  auto* self = const_cast<PianoRollView*>(this);
  if (!hasLayout_) self->rebuildLayout();
  if (!hasLayout_ || viewport() == nullptr || viewport()->width() < 2 || viewport()->height() < 2) {
    return "bend figure: no pane geometry - not measured";
  }
  // A cache key is what `noteBoxFor` derives every rectangle from; make sure one exists even if this is
  // asked before the first paint (the shell's --report runs after the window is shown, but a check must
  // not depend on paint ordering to be honest).
  self->ensureStaticCache();
  if (cacheRect_.isEmpty()) return "bend figure: no painted geometry - not measured";

  const int paneW = std::max(1, viewport()->width());
  const int paneH = std::max(1, viewport()->height());
  const int rowH = std::max(1, rowHeight_);

  // THE FIRST BENT NOTE THE PAINTER WOULD DRAW, for the selected track (or every track when none is
  // selected). The count is reported so "this song has no bent note" is visible rather than silent.
  const akseq::view::NoteRect* bent = nullptr;
  std::size_t bentCount = 0;
  for (const auto& note : layout_.notes) {
    if (selectedTrack_ >= 0 && static_cast<int>(note.track) != selectedTrack_) continue;
    if (note.pitchSlides.empty()) continue;
    ++bentCount;
    if (bent != nullptr) continue;
    for (const auto& s : note.pitchSlides) {
      if (std::abs(s.semitones) * rowH > 2) {  // a bend that leaves its own row by at least a pixel
        bent = &note;
        break;
      }
    }
  }
  if (bentCount == 0) {
    return "bend figure: bent=0 -> no pitch-slide note in this song, bend cull/hit not measured";
  }
  if (bent == nullptr) {
    return "bend figure: bent=" + std::to_string(bentCount) +
           " -> none leaves its row, bend cull/hit not measured";
  }

  const akseq::view::NoteRect note = *bent;
  const int savedScrollX = cacheScrollX_;
  const int savedScrollY = cacheScrollY_;

  // HORIZONTAL: put the note's left edge just right of the divider, so the horizontal cull cannot be the
  // reason anything below is invisible.
  const int noteBodyX = note.x - layout_.marginLeft;
  self->cacheScrollX_ = originX() + noteBodyX - (dividerX() + 8);
  const NoteBox base = noteBoxFor(note);
  const int bendUp = base.rect.top() - base.bounds.top();      // pixels of body above the row band
  const int bendDown = base.bounds.bottom() - base.rect.bottom();  // pixels below it

  std::string cull = "not measured (the bend does not leave its row)";
  std::string extent = "0px";
  const auto oldRuleVisible = [this](const NoteBox& box) {
    // THE CULL AS IT WAS BEFORE THIS FIX: the row rectangle only. Used to prove the measurement below is
    // a measurement of the defect rather than a scenario that was never culled.
    return box.rect.right() >= dividerX() && box.rect.left() <= cacheRect_.width() &&
           box.rect.bottom() >= rulerHeight() && box.rect.top() <= cacheRect_.height();
  };

  // ---- 1. THE CULL ---------------------------------------------------------------------------------
  // Put the row band two pixels OUTSIDE the pane edge it is nearest, so the bend's body is what crosses
  // the pane. Then the note must still be drawn; the pre-fix rule culls it here.
  if (std::max(bendUp, bendDown) > 2) {
    if (bendUp >= bendDown) {
      // The body rises above the row: push the note down past the bottom edge.
      self->cacheScrollY_ = savedScrollY + (base.rect.top() - (paneH + 2));
    } else {
      // The body descends below the row: push the note up past the top edge.
      self->cacheScrollY_ = savedScrollY + (base.rect.bottom() - (-2));
    }
    const NoteBox moved = noteBoxFor(note);
    const bool wasCulledByTheOldRule = !oldRuleVisible(moved);
    const bool crossesPane = moved.bounds.top() < paneH - 4 && moved.bounds.bottom() > rulerHeight() + 4;
    const int outside = bendUp >= bendDown ? moved.rect.top() - paneH : rulerHeight() - moved.rect.bottom();
    extent = std::to_string(moved.bounds.height()) + "px tall, row " + std::to_string(outside) +
             "px outside";
    cull = (moved.visible && wasCulledByTheOldRule && crossesPane)
               ? "PASS"
               : ("FAIL (row " + std::to_string(outside) + "px outside the pane, body " +
                  std::to_string(moved.bounds.top()) + ".." + std::to_string(moved.bounds.bottom()) +
                  ", drawn=" + (moved.visible ? "1" : "0") + ")");
  }

  // ---- 2. THE HIT ----------------------------------------------------------------------------------
  // Centre the note's row in the pane (both the row and the bend are on screen), then find a point that
  // is on the drawn band and NOT in the row rectangle — exactly the pixel the user says creates a new
  // note instead of picking the bent one.
  std::string hit = "not measured (no bend point lands in the pane)";
  {
    self->cacheScrollY_ = savedScrollY + (base.rect.top() - paneH / 2);
    const NoteBox centred = noteBoxFor(note);
    const QPolygonF edge = noteTopEdge(centred.rect, note);
    QPoint onBend(-1, -1);
    for (int i = 1; i < edge.size() && onBend.x() < 0; ++i) {
      for (const double t : {0.25, 0.5, 0.75}) {
        const QPointF p = edge.at(i - 1) + (edge.at(i) - edge.at(i - 1)) * t;
        const QPoint candidate(static_cast<int>(std::lround(p.x())),
                               static_cast<int>(std::lround(p.y())) + std::max(1, centred.rect.height() / 2));
        if (candidate.y() < 1 || candidate.y() > paneH - 2) continue;
        if (candidate.x() < dividerX() + 1 || candidate.x() > paneW - 2) continue;
        if (centred.rect.contains(candidate)) continue;
        // The candidate must be on the DRAWN body, found through the painter's own path — deliberately
        // NOT through the hit test that is being measured, or a hit test that stopped following the bend
        // could never fail this check.
        if (!noteShapePath(centred.rect, note).contains(QPointF(candidate))) continue;
        onBend = candidate;
        break;
      }
    }
    if (onBend.x() >= 0) {
      const bool shapeHits = noteShapeContains(centred.rect, note, onBend);
      const bool rowWouldMiss = !centred.rect.contains(onBend);
      const int offRow = onBend.y() < centred.rect.top() ? centred.rect.top() - onBend.y()
                                                         : onBend.y() - centred.rect.bottom();
      hit = (shapeHits && rowWouldMiss)
                ? ("PASS at (" + std::to_string(onBend.x()) + "," + std::to_string(onBend.y()) + "), " +
                   std::to_string(offRow) + "px off the note's row")
                : "FAIL (the drawn bend point is not a hit target)";
    }
  }

  self->cacheScrollX_ = savedScrollX;  // the view is left exactly as it was found
  self->cacheScrollY_ = savedScrollY;

  return "bend figure: bent=" + std::to_string(bentCount) + " extent=" + extent + " | bend cull " + cull +
         " | bend hit " + hit;
}

void PianoRollView::ensureStaticCache() {
  const int axisW = originX();
  const qreal dpr = devicePixelRatioF();
  const int w = std::max(1, viewport()->width());
  const int h = std::max(1, viewport()->height());
  const double ppt = pixelsPerTick();
  const int sx = horizontalScrollBar()->value();
  const int sy = verticalScrollBar()->value();

  // The cache is valid only for the exact frame it was built for. Comparing each of these is what
  // makes a stale song or a stale zoom impossible rather than merely unlikely.
  const bool hit = static_cast<const void*>(seq_) == cacheSeq_ &&
                   cacheSelectedTrack_ == selectedTrack_ && cachePpt_ == ppt &&
                   cacheScrollX_ == sx && cacheScrollY_ == sy && cacheW_ == w && cacheH_ == h &&
                   cacheRowHeight_ == rowHeight_ &&
                   cacheSelectedEventTrack_ == selectedEventTrack_ &&
                   cacheSelectedEventIndex_ == selectedEventIndex_ && !staticCache_.isNull();
  if (hit) {
    cacheReused_ = true;
    return;
  }
  cacheReused_ = false;

  // Published before painting, because noteBoxFor() derives every note rectangle from these.
  cacheScrollX_ = sx;
  cacheScrollY_ = sy;
  cacheRowHeight_ = rowHeight_;
  cacheRect_ = QRect(0, 0, w, h);

  // Device pixels, declared logical — the high-DPI rule this file already learned the hard way for
  // the axis pixmap in Q0.
  staticCache_ = QPixmap(static_cast<int>(w * dpr), static_cast<int>(h * dpr));
  staticCache_.setDevicePixelRatio(dpr);

  QPainter p(&staticCache_);
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setRenderHint(QPainter::TextAntialiasing, true);
  p.fillRect(QRect(0, 0, w, h), theme_.paneBg);
  p.setFont(theme_.uiFont(-1));

  const int rh = rulerHeight();
  const int bodyY = rh - sy;
  const int rowH = rowHeight_;
  // THE PITCH GRID STARTS AT THE DIVIDER, NOT AT THE TIMELINE ORIGIN.
  //
  // THIS IS THE USER'S "DIVIDER": the left edge of the grid pattern — the alternating pitch rows and their
  // rules. It used to begin at `axisW`, the shared timeline origin, which left the strip between the keyboard
  // and bar 1 flat and made THAT edge read as the divider. Their own test for it: "the divider is currently
  // being obscured by the yellow play head. You can tell because to the left of it, you can't see the similar
  // grid pattern from the right on the left side of it." Exactly — the playhead at tick 0 lands on the
  // timeline origin, and the pattern began there too.
  //
  // So the ROWS now begin at the keyboard's edge and run right, while the NOTES and the BAR LINES stay on the
  // timeline origin. The music has not moved by a pixel; what moved is the edge of the grid, which is the
  // thing the user has been pointing at. Splitting row-drawing from note-drawing is what makes "the divider
  // at the piano" and "the notation not shifted" compatible rather than contradictory.
  const int gridLeft = dividerX();
  const int bodyW = w - gridLeft;
  lastNotesPainted_ = 0;

  // ---- rows, grid and notes: everything that does not move while the playhead does ----
  //
  // The clip starts at the divider, so the rows cover the strip left of bar 1 as well; the keyboard is drawn
  // over the left of it afterwards.
  p.save();
  p.setClipRect(gridLeft, rh, bodyW, h - rh);

  for (const auto& row : layout_.rows) {
    const int y = bodyY + row.y;
    if (y + rowH < rh || y > h) continue;

    const int key = row.key;
    const bool isBlack = (key % 12) == 1 || (key % 12) == 3 || (key % 12) == 6 ||
                         (key % 12) == 8 || (key % 12) == 10;
    QColor rowBg;
    if (isBlack) {
      rowBg = theme_.windowBg;
    } else if (row.isOctave) {
      rowBg = theme_.panelBg;
    } else {
      rowBg = theme_.paneBg;
    }
    p.fillRect(QRect(gridLeft, y, bodyW, rowH), rowBg);

    // Horizontal grid line lining up with the piano key across the length of the timeline:
    p.setPen(row.isOctave ? theme_.gridLineStrong : theme_.gridLine);
    p.drawLine(gridLeft, y + rowH - 1, gridLeft + bodyW, y + rowH - 1);
  }

  for (const auto& line : layout_.grid) {
    // The SAME mapping as the notes: `xForTick` subtracts the core's page margin for the same reason.
    const int x = xForTick(line.tick);
    if (x < gridLeft - 1 || x > w) continue;
    p.setPen(line.tick == 0 ? theme_.gridLineStrong : theme_.gridLine);
    p.drawLine(x, rh, x, h);
  }

  // NOTE: the default background watermark (ui/maestro.svg) is deliberately NOT painted here. The user wants
  // it ONLY on the page shown when no song is loaded ("not all the other tabs"), and the empty state is the
  // Lead's EmptyStatePage in ui/shell.cpp. This pane must paint exactly what it painted before the SVG round:
  // rows, grid, notes.

  const double layoutPpt = static_cast<double>(layout_.rollWidth) / sequenceLastTick();
  (void)layoutPpt;  // noteBoxFor derives the width from the same quantity
  for (const auto& note : layout_.notes) {
    // docs/09 §9.4: only the selected region is drawn, unless nothing is selected.
    if (selectedTrack_ >= 0 && static_cast<int>(note.track) != selectedTrack_) continue;
    const NoteBox box = noteBoxFor(note);
    if (!box.visible) continue;
    ++lastNotesPainted_;

    const QColor instBase = theme_.instrumentColour(note.program);
    // The slur is also an indicator on the notes, matching the notes' colours.
    // Derived from the active instrument color so notes remain visually grouped by instrument.
    const QColor base = note.inSlur ? theme_.slurInstrumentColour(note.program) : instBase;
    // AND IT OVERLAPS THE NOTE BEFORE IT. A slur is "no gap and no new attack", so the slurred note is
    // drawn a few pixels wider on the left, running into the note it bends from instead of touching it
    // edge to edge. See the constants: this is a drawing convention, not a timing claim.
    QRect r = box.rect;
    if (note.slurredInto) r.setLeft(r.left() - kSlurOverlapPx);
    const bool isSelected = isNoteSelected(static_cast<int>(note.track), note.eventIndex);

    // Glowing brighter when selected
    const QColor baseColor = isSelected ? base.lighter(165) : base;

    // ONE STRAIGHT COLOUR. A note is a bar, and a bar reads best as a solid block.
    //
    // This was a vertical gradient with a lighter top edge, which is fine on a tall note and unreadable on
    // a short one: at a working zoom a 16-tick note is 1-2px wide and 2-4px tall, so the gradient became
    // dithered noise and the highlight ate the top half of the block. The user's words were "the piano roll
    // bars look wrong too. Maybe just have them one straight colour."
    //
    // The shading is kept only when the block is tall enough for it to be visible AT ALL, and the corners
    // are square so adjacent notes in a run do not show a scalloped edge.
    p.setPen(Qt::NoPen);
    if (showNoteVolumeGradient_ && r.width() >= 2) {
      const std::int32_t noteStart = static_cast<std::int32_t>(note.tick);
      const std::int32_t noteEnd = noteStart + std::max<std::int32_t>(1, note.ticks);
      const auto& pts = volumePointsForTrack(static_cast<int>(note.track));
      auto it = std::upper_bound(pts.begin(), pts.end(), noteStart,
                                 [](std::int32_t t, const akseq::edit::EffectPoint& pt) {
                                   return t < pt.tick;
                                 });
      const int idx0 = (it == pts.begin()) ? -1 : static_cast<int>(it - pts.begin()) - 1;
      bool prevFading = (idx0 >= 0 && pts[static_cast<std::size_t>(idx0)].fadeStart);
      int prevLevel = sampleVolumeAt(pts, noteStart);

      QLinearGradient grad(QPointF(r.left(), 0.0), QPointF(r.right(), 0.0));
      grad.setColorAt(0.0, volumeShadeColor(baseColor, prevLevel));
      for (int k = idx0 + 1; k < static_cast<int>(pts.size()); ++k) {
        const auto& pt = pts[static_cast<std::size_t>(k)];
        if (pt.tick >= noteEnd) break;
        const double pos = std::clamp(
            static_cast<double>(pt.tick - noteStart) / static_cast<double>(noteEnd - noteStart),
            0.0, 1.0);
        if (!prevFading && pt.value != prevLevel) {
          grad.setColorAt(std::max(0.0, pos - 0.0005), volumeShadeColor(baseColor, prevLevel));
        }
        grad.setColorAt(pos, volumeShadeColor(baseColor, pt.value));
        prevLevel = pt.value;
        prevFading = pt.fadeStart;
      }
      grad.setColorAt(1.0, volumeShadeColor(baseColor, sampleVolumeAt(pts, noteEnd)));
      p.setBrush(grad);
    } else if (r.height() >= 9 && r.width() >= 4) {
      QLinearGradient grad(r.topLeft(), r.bottomLeft());
      if (isSelected) {
        grad.setColorAt(0.0, baseColor.lighter(135));
        grad.setColorAt(0.5, baseColor);
        grad.setColorAt(1.0, baseColor.darker(110));
      } else {
        grad.setColorAt(0.0, base.lighter(118));
        grad.setColorAt(1.0, base);
      }
      p.setBrush(grad);
    } else {
      p.setBrush(baseColor);
    }

    const bool bent = noteIsBent(note);
    const QPainterPath shape = noteShapePath(r, note);
    if (bent) {
      p.drawPath(shape);
    } else {
      p.drawRect(r);
    }

    // The 1px instrument rim, so the colour change does not hide which instrument the note is on — BUT ONLY WHERE
    // THERE IS ROOM FOR IT. A rim needs two pixels of the block's width to itself, so on a slurred 1-3px
    // note the rim would BE the block and the colour change would vanish: measured on "Still More Fighting"
    // at the working zoom, where the slur runs are sixteenth notes 1-3px wide, the notes came out looking
    // pink with an amber edge — the reverse of what the user asked for. Below the threshold the fill wins.
    if (note.inSlur && r.width() >= 7 && r.height() >= 7) {
      p.setPen(QPen(instBase, 1.0));
      p.setBrush(Qt::NoBrush);
      // The rim traces the shape that was FILLED: on a bent note that is the bend, not the old rectangle.
      if (bent) {
        p.drawPath(shape);
      } else {
        p.drawRect(r.adjusted(0, 0, -1, -1));
      }
    }
    // The selection outline and glowing aura:
    if (isSelected) {
      p.save();
      // Outer bright glow halo
      QColor glow = base.lighter(210);
      glow.setAlpha(190);
      p.setPen(QPen(glow, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      p.setBrush(Qt::NoBrush);
      if (bent) {
        p.drawPath(shape);
      } else {
        p.drawRoundedRect(r.adjusted(-1, -1, 1, 1), metrics::kRadiusSmall + 1, metrics::kRadiusSmall + 1);
      }
      // Inner crisp white highlight
      p.setPen(QPen(Qt::white, 1.2));
      if (bent) {
        p.drawPath(shape);
      } else {
        p.drawRect(r.adjusted(0, 0, -1, -1));
      }
      p.restore();
    }
  }

  // ---- THE SLUR ARCS, drawn after every note so a curve is never buried under the blocks --------
  //
  // One arc per note a slur bends INTO, from the note it bends FROM to that note's own head. Its tail
  // lands `kSlurOverlapPx` INSIDE the previous note's block, which is the "notation overlapping the
  // previous note" the user asked for: the curve's own tail does the overlapping, so the notes keep their
  // real positions and only the figure reads as connected.
  //
  // BOTH ENDS COME FROM THE DRAWN RECTANGLES, AND THAT IS THE FIX FOR A DEAD ARC. The first version took
  // the tail from `xForTick(note.slurFromTick)` — a SECOND derivation of where the previous note is — and
  // the head from the note's own box. Those two are computed at different times: `NoteRect::x` is fixed
  // when the layout is built, while `xForTick` resolves `pixelsPerTick()` live, and on a pane whose zoom
  // is "fit" (the default: `notationZoom=0`, so the scale resolves against the pane's CURRENT width) the
  // two disagree. MEASURED on "119 The Serpent Trench", with a counter inside this loop and a temporary
  // probe colour in `theme_.slurCurve`: the first paint drew 766 arcs and EVERY later paint drew 0,
  // because `toX < fromX` held for every note — and a pixel diff of the arcs-on and arcs-off builds was
  // 0 pixels, i.e. the arcs were never on screen. Anchoring the tail to `noteBoxFor(from)` — the same
  // function that draws the note — removes the disagreement by construction rather than by tolerance.
  {
    std::map<std::tuple<std::size_t, std::uint32_t, int>, const akseq::view::NoteRect*> byNote;
    for (const auto& n : layout_.notes) {
      byNote.emplace(std::make_tuple(n.track, n.tick, n.key), &n);
    }
    for (const auto& note : layout_.notes) {
      if (!note.slurredInto) continue;
      if (selectedTrack_ >= 0 && static_cast<int>(note.track) != selectedTrack_) continue;
      const auto from = byNote.find(std::make_tuple(note.track, note.slurFromTick, note.slurFromKey));
      if (from == byNote.end()) continue;
      const NoteBox to = noteBoxFor(note);
      const NoteBox tail = noteBoxFor(*from->second);
      if (!to.visible || !tail.visible) continue;
      // The tail starts inside the previous note's block, and never to the right of this note's head.
      const int fromX = std::min(tail.rect.right() - kSlurOverlapPx, to.rect.left());
      const int toX = to.rect.left();
      const int fromY = tail.rect.top();
      const int toY = to.rect.top();
      const int lift = std::min(fromY, toY) - kSlurArcLift;
      QPainterPath arc;
      arc.moveTo(fromX, fromY);
      arc.quadTo((fromX + toX) / 2, 2 * lift - (fromY + toY) / 2, toX, toY);
      p.setBrush(Qt::NoBrush);
      // The slur indicator arc matches the note's color:
      p.setPen(QPen(theme_.slurCurveColour(static_cast<int>(note.track)), 1.3));
      p.drawPath(arc);
    }
  }

  p.restore();

  // Slur (0xCC..0xCD) and Legato (0xD0..0xD1) timeline span strips along the top of the grid.
  if (seq_ != nullptr && !seq_->tracks.empty()) {
    const int activeTrack =
        (selectedTrack_ >= 0 && selectedTrack_ < static_cast<int>(seq_->tracks.size())) ? selectedTrack_ : 0;
    const auto& trk = seq_->tracks[static_cast<std::size_t>(activeTrack)];
    const int endTick = std::max<int>(trk.endTick, static_cast<int>(sequenceLastTick()));
    p.save();
    p.setClipRect(gridLeft, rh, bodyW, h - rh);
    if (driverSupportsSlur_ && seq_->driver != akseq::codec::akao::SourceDriver::LufiaSnes) {
      bool slurOn = false;
      std::int32_t spanStart = 0;
      QColor slurCol = theme_.effectColour(akseq::edit::EffectKind::Slur, Theme::EffectSegmentType::Set);
      slurCol.setAlpha(200);
      for (const auto& ev : trk.events) {
        if (ev.category != akseq::codec::akao::Category::Control) continue;
        if (ev.opcode == 0xCC && !slurOn) {
          slurOn = true;
          spanStart = ev.tick;
        } else if (ev.opcode == 0xCD && slurOn) {
          const int sx0 = std::max(gridLeft, xForTick(spanStart));
          const int sx1 = std::min(w, xForTick(ev.tick));
          if (sx1 > sx0) p.fillRect(QRect(sx0, rh, sx1 - sx0, 2), slurCol);
          slurOn = false;
        }
      }
      if (slurOn) {
        const int sx0 = std::max(gridLeft, xForTick(spanStart));
        const int sx1 = std::min(w, xForTick(endTick));
        if (sx1 > sx0) p.fillRect(QRect(sx0, rh, sx1 - sx0, 2), slurCol);
      }
    }
    if (driverSupportsLegato_) {
      bool legOn = false;
      std::int32_t spanStart = 0;
      QColor legCol = theme_.effectColour(akseq::edit::EffectKind::Legato, Theme::EffectSegmentType::Set);
      legCol.setAlpha(200);
      for (const auto& ev : trk.events) {
        if (ev.category != akseq::codec::akao::Category::Control) continue;
        if (ev.opcode == 0xD0 && !legOn) {
          legOn = true;
          spanStart = ev.tick;
        } else if (ev.opcode == 0xD1 && legOn) {
          const int lx0 = std::max(gridLeft, xForTick(spanStart));
          const int lx1 = std::min(w, xForTick(ev.tick));
          if (lx1 > lx0) p.fillRect(QRect(lx0, rh + 3, lx1 - lx0, 2), legCol);
          legOn = false;
        }
      }
      if (legOn) {
        const int lx0 = std::max(gridLeft, xForTick(spanStart));
        const int lx1 = std::min(w, xForTick(endTick));
        if (lx1 > lx0) p.fillRect(QRect(lx0, rh + 3, lx1 - lx0, 2), legCol);
      }
    }
    p.restore();
  }

  // ---- seek/measure ruler (when popped out into an external window) ----
  if (rh > 0) {
    p.fillRect(QRect(0, 0, w, rh), theme_.headerBg);
    p.setPen(theme_.border);
    p.drawLine(0, rh - 1, w, rh - 1);
    for (const auto& mark : layout_.grid) {
      const int x = xForTick(mark.tick);
      if (x < axisW - 1 || x > w) continue;
      const bool strong = mark.tick == 0;
      p.setPen(strong ? theme_.gridLineStrong : theme_.gridLine);
      p.drawLine(x, strong ? 0 : rh - 6, x, rh - 1);
    }

    // ---- THE MEASURE NUMBERS ----
    //
    // ONLY CERTAIN GROUPS ARE LABELLED. The user (2026-10-24): "we should definitely work on the
    // sequencer header measure numbers to only show certain groups of numbers so when someone zooms
    // out the numbers don't all get mashed together." At a readable zoom every measure is numbered;
    // zoomed out the labels are thinned to the smallest power of two whose spacing fits the text
    // (1 → 2 → 4 → 8 … measures between labels, keeping measure 1 as the first label), and a
    // last-resort overlap guard covers a metre change or a four-digit number. Tick lines are unchanged.
    double pixelsPerMeasure = 0.0;
    for (std::size_t i = 1; i < measures_.size(); ++i) {
      const std::int32_t gap = measures_[i].tick - measures_[i - 1].tick;
      if (gap > 0) {
        pixelsPerMeasure = static_cast<double>(gap) * pixelsPerTick();
        break;
      }
    }
    const int labelStride = measureLabelStride(pixelsPerMeasure);
    int lastLabelRight = -1000000;
    for (const auto& mark : measures_) {
      const int x = xForTick(mark.tick);
      if (x < axisW - 1 || x > w) continue;
      constexpr int kLabelRoom = 22;
      if (x + kLabelRoom > w) continue;
      if (mark.number <= 0 || (mark.number - 1) % labelStride != 0) continue;
      const bool strong = (mark.number % 4 == 1);
      const QString label = QString::number(mark.number);
      const int labelWidth = p.fontMetrics().horizontalAdvance(label);
      if (x + 3 <= lastLabelRight + 2) continue;
      p.setPen(strong ? theme_.textDim : theme_.textFaint);
      p.drawText(QRect(x + 3, 0, std::max(kLabelRoom, labelWidth + 2), rh),
                 Qt::AlignLeft | Qt::AlignVCenter, label);
      lastLabelRight = x + 3 + labelWidth;
    }

    if (seq_ != nullptr && !seq_->markers.empty()) {
      QFont markerFont = p.font();
      markerFont.setPixelSize(10);
      markerFont.setBold(true);
      p.setFont(markerFont);
      for (const auto& marker : seq_->markers) {
        const int x = xForTick(marker.tick);
        if (x < axisW - 1 || x > w) continue;
        p.setPen(QPen(theme_.accent, 1.5, Qt::DashLine));
        p.drawLine(x, 0, x, rh - 1);

        const QString name = QString::fromStdString(marker.name);
        const int textW = p.fontMetrics().horizontalAdvance(name);
        const QRect badgeRect(x + 2, 2, textW + 8, rh - 4);
        p.fillRect(badgeRect, theme_.accent.darker(150));
        p.setPen(theme_.accent);
        p.drawRect(badgeRect);
        p.setPen(theme_.textPrimary);
        p.drawText(badgeRect, Qt::AlignCenter, name);
      }
    }
  }

  // ---- THE PITCH AXIS: THE PIANO KEY COLUMN, DRAWN INLINE -----------------------------------
  //
  // It used to be a separate pixmap built with its own idea of where the rows are and then blitted at a
  // guessed offset, and every bug this column has had came from that gap: a pixmap the height of the
  // whole viewport blitted at `kRulerHeight` (so every key sat one ruler-height below its row), a
  // destination rect that ignored the pixmap's devicePixelRatio and stretched the keys to twice their
  // size, and a cache keyed on a row height that had not been computed yet.
  //
  // There is no reason for the indirection. The keys are drawn HERE, from `bodyY` and `rowH` — the same
  // two numbers the grid, the octave shading and the notes are drawn from — so a key cannot be at a
  // different height from the row it names. 63 rounded rectangles per frame is not a cost worth a cache
  // and three classes of misalignment.
  paintKeyColumn(p, bodyY, rowH);

  cacheSeq_ = seq_;
  cacheSelectedTrack_ = selectedTrack_;
  cacheSelectedEventTrack_ = selectedEventTrack_;
  cacheSelectedEventIndex_ = selectedEventIndex_;
  cachePpt_ = ppt;
  cacheScrollX_ = sx;
  cacheScrollY_ = sy;
  cacheW_ = w;
  cacheH_ = h;
  cacheRowHeight_ = rowHeight_;
}

int PianoRollView::horizontalOffset() const {
  return horizontalScrollBar() == nullptr ? 0 : horizontalScrollBar()->value();
}

int PianoRollView::xForTick(std::int32_t tick) const {
  // NO marginLeft: the body starts at `originX`, and the notes are re-based on the body too.
  const int bodyX = originX() - horizontalScrollBar()->value();
  return bodyX + static_cast<int>(std::lround(static_cast<double>(tick) * pixelsPerTick()));
}

std::int32_t PianoRollView::tickForX(int x) const {
  const double ppt = pixelsPerTick();
  if (ppt <= 0.0) return 0;
  const int bodyX = originX() - horizontalScrollBar()->value();
  const double tick = static_cast<double>(x - bodyX) / ppt;
  return static_cast<std::int32_t>(std::clamp<double>(tick, 0.0, sequenceLastTick()));
}

void PianoRollView::seekFromX(int x) {
  std::int32_t tick = tickForX(x);

  // The snap ladder is the Win32 shell's, step for step (app/main.cpp seekToTick): beat is the
  // sequence's own ticksPerBeat, measure is that times its beatsPerMeasure, both falling back to
  // ppqn and 4/4 when the sequence declares no meter — because the ruler still has to be usable on a
  // song that declares nothing.
  if (snapGrid_.enabled) {
    const int perBeat = meterTicksPerBeat_ > 0 ? meterTicksPerBeat_ : seqPpqn_;
    const int beats = meterBeatsPerMeasure_ > 0 ? meterBeatsPerMeasure_ : 4;
    // THE SNAP PANE'S OWN LADDER, not the old three-state one: the step is the same arithmetic the guide line
    // uses, so a seek lands where the line was drawn.
    const int step = snapGrid_.stepTicks(perBeat, beats, snapBpm_, pixelsPerTick());
    if (step > 1) tick = (tick / step) * step;
  }

  tick = std::clamp<std::int32_t>(tick, 0, static_cast<std::int32_t>(sequenceLastTick()));
  if (tick == playheadTick_) return;
  playheadTick_ = tick;
  viewport()->update();
  emit playheadSeeked(tick);
}

// THE KEY CLICK, IN ONE PLACE.
//
// The mouse path and the headless check both come through here, so the check cannot pass by driving a path
// the user cannot reach — and a missing `connect` in the shell leaves the Playback's audition count at zero,
// which is what makes the check meaningful rather than decorative.
void PianoRollView::auditionKey(int key) {
  soundingKeys_ = {key};
  viewport()->update();
  emit pianoKeyClicked(key);
}

// WHICH KEY IS DRAWN AT THIS POSITION — from the SAME offsets the painter uses, in one function, so paint and
// hit test cannot drift apart.
//
// ONLY THE KEYBOARD AUDITIONS. The test is `dividerX()`, not `originX()`: the strip between the divider and
// bar 1 is GRID (the pitch rows run through it), so a click there must not play a note. The user: "clicking
// the left side of the grid causes the note to play when it should only play when the keyboard is clicked."
// The wider test was right while the whole column up to 236 was the keyboard's; now that the keyboard is 56px
// and the grid starts at its edge, the two are the same question as `keySpanW`.
//
// `bodyY` MUST INCLUDE `kRulerHeight`. The keys are drawn at `kRulerHeight - scrollY + row.y` (see
// `paintKeyColumn`), and this hit test used the bare `-scrollY`, so every click resolved about a ruler's
// height BELOW the key under the cursor: clicking a drawn key sounded the row beneath it, and the bottom
// strip of the column — as tall as the ruler — hit no row at all and was silent.
int PianoRollView::keyAt(const QPoint& pos) const {
  if (pos.x() >= dividerX()) return -1;
  const int bodyY = rulerHeight() - verticalScrollBar()->value();
  for (const auto& row : layout_.rows) {
    const int y = bodyY + row.y;
    if (pos.y() >= y && pos.y() < y + rowHeight_) return row.key;
  }
  return -1;
}

int PianoRollView::pitchKeyAtY(int y) const {
  if (layout_.rows.empty()) const_cast<PianoRollView*>(this)->rebuildLayout();
  if (layout_.rows.empty() || rowHeight_ <= 0) return -1;
  const int bodyY = rulerHeight() - verticalScrollBar()->value();
  for (const auto& row : layout_.rows) {
    const int rowY = bodyY + row.y;
    if (y >= rowY && y < rowY + rowHeight_) return row.key;
  }
  return -1;
}

void PianoRollView::setShowRuler(bool show) {
  if (showRuler_ == show) return;
  showRuler_ = show;
  if (rulerCornerCap_ != nullptr) rulerCornerCap_->setFixedHeight(rulerHeight());
  invalidateStaticCache();
  updateScrollBars();
  viewport()->update();
}

void PianoRollView::setDetached(bool detached) {
  if (detached_ == detached) return;
  detached_ = detached;
  viewport()->update();
}

void PianoRollView::setTool(PianoRollTool tool) {
  if (tool == PianoRollTool::Line) return;
  if (currentTool_ == tool) return;
  currentTool_ = tool;
  const QPoint pos = viewport()->mapFromGlobal(QCursor::pos());
  updateHoverCursor(pos, QGuiApplication::keyboardModifiers());
  viewport()->update();
  emit toolChanged(tool);
}

void PianoRollView::showToolPopup(const QPoint& globalPos) {
  auto* popup = new ToolPopupWidget(this, theme_);
  popup->move(globalPos - QPoint(popup->width() / 2, popup->height() / 2));
  popup->show();
}

void PianoRollView::setProgramLabels(const QStringList& labels) {
  programLabels_ = labels;
}

void PianoRollView::setDriverCapabilities(bool supportsChords, bool supportsSlur,
                                          bool supportsLegato) {
  if (polyphonicTrackMode_ == supportsChords && driverSupportsSlur_ == supportsSlur &&
      driverSupportsLegato_ == supportsLegato) {
    return;
  }
  polyphonicTrackMode_ = supportsChords;
  driverSupportsSlur_ = supportsSlur;
  driverSupportsLegato_ = supportsLegato;
  if (polyphonicTrackMode_ || !driverSupportsSlur_) {
    autoSlurEnabled_ = false;
  }
  invalidateStaticCache();
  viewport()->update();
}

void PianoRollView::setAutoSlurEnabled(bool enabled) {
  const bool next = enabled && !polyphonicTrackMode_ && driverSupportsSlur_;
  if (autoSlurEnabled_ == next) return;
  autoSlurEnabled_ = next;
  viewport()->update();
}

bool PianoRollView::isSlurActiveAt(int track, std::int32_t tick) const {
  if (seq_ == nullptr || track < 0 || track >= static_cast<int>(seq_->tracks.size())) return false;
  if (seq_->driver == akseq::codec::akao::SourceDriver::LufiaSnes) return false;
  bool slurOn = false;
  for (const auto& ev : seq_->tracks[static_cast<std::size_t>(track)].events) {
    if (ev.tick > tick) continue;
    if (ev.category == akseq::codec::akao::Category::Control) {
      if (ev.opcode == 0xCC) slurOn = true;
      else if (ev.opcode == 0xCD) slurOn = false;
    }
  }
  return slurOn;
}

bool PianoRollView::isSlurActiveInSpan(int track, std::int32_t startTick, std::int32_t endTick) const {
  if (seq_ == nullptr || track < 0 || track >= static_cast<int>(seq_->tracks.size())) return false;
  if (seq_->driver == akseq::codec::akao::SourceDriver::LufiaSnes) return false;
  const std::int32_t lo = std::min(startTick, endTick);
  const std::int32_t hi = std::max(startTick, endTick);
  bool slurOn = false;
  for (const auto& ev : seq_->tracks[static_cast<std::size_t>(track)].events) {
    if (ev.tick > hi) continue;
    if (ev.category == akseq::codec::akao::Category::Control) {
      if (ev.opcode == 0xCC) {
        slurOn = true;
        if (ev.tick >= lo) return true;
      } else if (ev.opcode == 0xCD) {
        slurOn = false;
      }
    }
  }
  return slurOn;
}

bool PianoRollView::isLegatoActiveAt(int track, std::int32_t tick) const {
  if (!driverSupportsLegato_ || seq_ == nullptr || track < 0 ||
      track >= static_cast<int>(seq_->tracks.size())) {
    return false;
  }
  if (seq_->driver == akseq::codec::akao::SourceDriver::LufiaSnes) return false;
  bool legOn = false;
  for (const auto& ev : seq_->tracks[static_cast<std::size_t>(track)].events) {
    if (ev.tick > tick) continue;
    if (ev.category == akseq::codec::akao::Category::Control) {
      if (ev.opcode == 0xD0) legOn = true;
      else if (ev.opcode == 0xD1) legOn = false;
    }
  }
  return legOn;
}

bool PianoRollView::allowSlurOverlapInSpan(int track, std::int32_t startTick,
                                           std::int32_t endTick) const {
  if (polyphonicTrackMode_) return true;
  if (driverSupportsSlur_ && autoSlurEnabled_) return true;
  return isSlurActiveInSpan(track, startTick, endTick);
}

int PianoRollView::maxTinySlurOverlapFor(const akseq::view::NoteRect& other) const {
  constexpr int kMaxTinyOverlapTicks = 4;
  return std::min(kMaxTinyOverlapTicks, std::max(1, static_cast<int>(other.ticks) / 2));
}

int PianoRollView::clampMonoLength(int track, std::int32_t startTick, int requestedTicks,
                                   std::size_t excludeEvent, bool ignoreSelected,
                                   bool slurAllowed) const {
  if (polyphonicTrackMode_) return std::max(1, requestedTicks);
  int bestGap = -1;
  akseq::view::NoteRect nextNote{};
  for (const auto& other : layout_.notes) {
    if (static_cast<int>(other.track) != track) continue;
    if (excludeEvent != SIZE_MAX && other.eventIndex == excludeEvent) continue;
    if (ignoreSelected && isNoteSelected(static_cast<int>(other.track), other.eventIndex)) continue;
    if (static_cast<std::int32_t>(other.tick) <= startTick) continue;
    const int gap = static_cast<int>(other.tick) - startTick;
    if (bestGap < 0 || gap < bestGap) {
      bestGap = gap;
      nextNote = other;
    }
  }
  if (bestGap < 0) return std::max(1, requestedTicks);
  const int maxTicks = slurAllowed ? (bestGap + maxTinySlurOverlapFor(nextNote)) : bestGap;
  return std::max(1, std::min(requestedTicks, maxTicks));
}

void PianoRollView::showInstrumentPopup(const QPoint& globalPos, int currentProgram) {
  auto* popup = new QWidget(this, Qt::Popup | Qt::FramelessWindowHint);
  popup->setAttribute(Qt::WA_DeleteOnClose, true);
  popup->setFixedSize(260, 300);
  popup->setStyleSheet(QStringLiteral(
      "QWidget#instPopup { background: %1; border: 1.5px solid %2; border-radius: 8px; }"
      "QLabel { color: %3; font-weight: bold; background: transparent; }"
      "QLineEdit { background: %4; color: %3; border: 1px solid %5; border-radius: 4px; padding: 3px 6px; }"
      "QListWidget { background: %4; color: %3; border: 1px solid %5; border-radius: 4px; }"
      "QListWidget::item { padding: 3px 6px; }"
      "QListWidget::item:selected { background: %2; color: %6; }")
      .arg(theme_.windowBg.name(), theme_.accent.name(), theme_.textPrimary.name(),
           theme_.controlBg.name(), theme_.border.name(), theme_.textOnAccent.name()));
  popup->setObjectName(QStringLiteral("instPopup"));

  auto* layout = new QVBoxLayout(popup);
  layout->setContentsMargins(8, 8, 8, 8);
  layout->setSpacing(6);

  auto* title = new QLabel(QString::fromStdString(akseq::loc::tr("note.instrument.title")), popup);
  title->setFont(theme_.uiFont(-1, true));
  layout->addWidget(title);

  auto* filterEdit = new QLineEdit(popup);
  filterEdit->setPlaceholderText(QString::fromStdString(akseq::loc::tr("note.instrument.search")));
  filterEdit->setFont(theme_.uiFont(-2));
  layout->addWidget(filterEdit);

  auto* list = new QListWidget(popup);
  list->setFont(theme_.uiFont(-2));
  const auto populate = [this, list, currentProgram](const QString& needle) {
    list->clear();
    QListWidgetItem* currentItem = nullptr;
    const QString query = needle.trimmed();
    for (int program = 0; program < 128; ++program) {
      const QString rawName =
          program < programLabels_.size() ? programLabels_[program].trimmed() : QString();
      const QString label = rawName.isEmpty()
                                ? QStringLiteral("%1: Program %1").arg(program)
                                : QStringLiteral("%1: %2").arg(program).arg(rawName);
      if (!query.isEmpty() && !label.contains(query, Qt::CaseInsensitive)) continue;
      auto* item = new QListWidgetItem(label, list);
      item->setData(Qt::UserRole, program);
      if (program == currentProgram) currentItem = item;
    }
    if (currentItem != nullptr) {
      list->setCurrentItem(currentItem);
      list->scrollToItem(currentItem, QAbstractItemView::PositionAtCenter);
    } else if (list->count() > 0) {
      list->setCurrentRow(0);
    }
  };
  populate(QString());
  layout->addWidget(list, 1);

  connect(filterEdit, &QLineEdit::textChanged, popup, populate);
  connect(list, &QListWidget::itemClicked, popup, [this, popup](QListWidgetItem* item) {
    if (item == nullptr) return;
    const int program = item->data(Qt::UserRole).toInt();
    popup->close();
    emit noteInstrumentChangeRequested(program);
  });
  connect(filterEdit, &QLineEdit::returnPressed, popup, [this, list, popup]() {
    if (QListWidgetItem* item = list->currentItem()) {
      const int program = item->data(Qt::UserRole).toInt();
      popup->close();
      emit noteInstrumentChangeRequested(program);
    }
  });

  popup->move(globalPos);
  popup->show();
  filterEdit->setFocus();
}

bool PianoRollView::gridStripIsNotKeyboardForCheck() const {  // THE USER'S SECOND REPORT, AS A CHECK: a click on the grid to the LEFT of bar 1 must not audition.
  //
  // Probed at three x positions across the strip, at a y that IS over a key row — so if the audition branch
  // still covered the strip, `keyAt` returns a key here and this fails. Without the y, a "no key" answer
  // could just mean the probe missed every row, which would prove nothing.
  //
  // The layout is built on demand, because this can be asked before the pane has ever painted.
  if (layout_.rows.empty()) const_cast<PianoRollView*>(this)->rebuildLayout();
  if (layout_.rows.empty()) return false;
  const int bodyY = rulerHeight() - verticalScrollBar()->value();
  const int y = bodyY + layout_.rows.front().y + std::max(1, rowHeight_ / 2);
  const int midStrip = (dividerX() + originX()) / 2;
  return keyAt(QPoint(dividerX() + 1, y)) < 0 && keyAt(QPoint(midStrip, y)) < 0 &&
         keyAt(QPoint(originX() - 1, y)) < 0 && keyAt(QPoint(dividerX() - 1, y)) >= 0;
}

int PianoRollView::notesVisibleLeftOfOriginForCheck() {
  // THE USER'S FIRST REPORT, AS A NUMBER: "when notes scroll left they don't continue to display, they
  // disappear or masked".
  //
  // The masking was `noteBoxFor`'s visibility test against `originX()`. This puts the painter's OWN horizontal
  // offset at the value that lands the earliest note in the layout inside the strip between the divider and
  // bar 1, counts the notes drawn with their left edge left of bar 1, and restores the offset.
  //
  // THE OFFSET IS SET DIRECTLY rather than by moving the scrollbar, and that is deliberate: at a zoom where
  // the song fits the pane there is no scroll range at all, so a scroll-driven version of this check skipped
  // exactly when a user would not have hit the bug — and a check that skips proves nothing. `cacheScrollX_` is
  // the number the painter uses, so this measures the masking rule itself. The scrollbar is not touched, so
  // the visible view is unchanged.
  //
  // Answers -1 when it cannot be set up (no song, no layout, no painted geometry, or the note does not land
  // where it was aimed), so "could not test" is never reported as a pass.
  if (seq_ == nullptr) return -1;
  if (!hasLayout_) rebuildLayout();
  if (layout_.notes.empty() || layout_.rows.empty()) return -1;
  ensureStaticCache();  // guarantees cacheRect_/cacheScrollY_ are live even if the pane has not painted
  if (cacheRect_.isEmpty()) return -1;

  const akseq::view::NoteRect& first = layout_.notes.front();
  const int noteBodyX = first.x - layout_.marginLeft;  // its x with the body's origin at 0
  const int wanted = dividerX() + 10;
  const int savedScrollX = cacheScrollX_;
  cacheScrollX_ = originX() + noteBodyX - wanted;

  int leftOfBarOne = 0;
  for (const auto& note : layout_.notes) {
    const NoteBox box = noteBoxFor(note);
    if (!box.visible) continue;
    if (box.rect.left() < originX()) ++leftOfBarOne;
  }
  const NoteBox firstBox = noteBoxFor(first);
  const bool firstLanded = firstBox.visible && firstBox.rect.left() < originX() &&
                           firstBox.rect.left() >= dividerX() - 1;

  cacheScrollX_ = savedScrollX;  // the view is left exactly as it was found

  return firstLanded ? leftOfBarOne : -1;
}

int PianoRollView::paneResizeCheck(int deltaPixels) {
  // THE USER'S LAST REPORTS, AS A NUMBER:
  //
  //   "whenever the piano roll / effects rack divider moves up or down the notes, and part of the keyboard
  //    disappear"
  //   "moving that divider should not vertically scale, I think at one point I noticed it was"
  //
  // The splitter is driven for real — the WIDGET is resized in HEIGHT ONLY, which is what dragging the divider
  // does — and two things are then measured against the pane it now has:
  //
  //   1. THE VERTICAL SCALE MUST NOT HAVE FOLLOWED THE PANE. The row height is the piano's vertical scale; if
  //      it changes when the divider moves, the whole keyboard (and every note) rescales under the user.
  //   2. EVERY ROW MUST BE VISIBLE OR REACHABLE. Either the keyboard still fits what is drawn, or the vertical
  //      scrollbar reaches the rest of it — rows that are neither are the "part of the keyboard disappears".
  //
  // Returns 0 when both hold, 1 when the scale followed the pane, 2 when rows are unreachable, and -1 when the
  // check could not be set up. The rebuild rule used for the measurement is the PAINT PATH'S OWN
  // (`if (!hasLayout_) rebuildLayout()`), so this measures the layout the painter would use.
  if (seq_ == nullptr) return -1;
  const int savedW = width();
  const int savedH = height();
  if (savedW <= 0 || savedH <= 240) return -1;

  invalidateStaticCache();
  hasLayout_ = false;
  rebuildLayout();
  if (!hasLayout_) return -1;
  const int rowHeightBefore = rowHeight_;

  resize(savedW, std::max(140, savedH + deltaPixels));
  if (!hasLayout_) rebuildLayout();

  const int drawable = std::max(1, viewport()->height() - rulerHeight());
  const int rowH = std::max(1, rowHeight_);
  const int rows = static_cast<int>(layout_.rows.size());
  const int total = rows * rowH;
  const int reachable = drawable + (verticalScrollBar() == nullptr ? 0 : verticalScrollBar()->maximum());
  const bool scaleFollowedThePane = rowHeight_ != rowHeightBefore;
  const bool rowsReachable = total <= reachable + rowH;  // a row of slack for the rounding at the edges

  // LEAVE THE PANE EXACTLY AS IT WAS FOUND — size and layout.
  resize(savedW, savedH);
  invalidateStaticCache();
  hasLayout_ = false;
  if (scaleFollowedThePane) return 1;
  if (!rowsReachable) return 2;
  return 0;
}

int PianoRollView::notesDrawnThroughTiesForCheck() const {
  // HOW MANY NOTES ARE DRAWN LONGER THAN THEIR OWN EVENT, which can only happen when the Ties that follow them
  // have been folded into the drawn length.
  //
  // The user: "note lengths don't seem to match what note length is actually playing." The player has always
  // honoured ties — a Tie "has no sound of its own: it extends the note before it by its own delta", and 0x86
  // alone occurs 5,128 times in the FF7 set — while the views read `Event::duration`, so a tied note was DRAWN
  // for its first delta and SOUNDED for the whole chain. Zero here, in a song full of tied notes, is that
  // report as a number.
  //
  // The comparison is the DRAWN WIDTH against the event's own duration, so it cannot pass by re-deriving the
  // answer from the same helper the painter used.
  if (seq_ == nullptr) return -1;
  if (layout_.notes.empty()) const_cast<PianoRollView*>(this)->rebuildLayout();
  if (layout_.notes.empty()) return -1;
  const double ppt = pixelsPerTick();
  if (ppt <= 0.0) return -1;

  int drawnThroughTies = 0;
  for (const auto& note : layout_.notes) {
    if (note.track >= seq_->tracks.size()) continue;
    const auto& events = seq_->tracks[note.track].events;
    if (note.eventIndex >= events.size()) continue;
    const double drawnTicks = static_cast<double>(note.w) / ppt;
    // AGAINST `deltaTime`, NOT `duration`: the span as WRITTEN is what a note with no tie gets, so only a note
    // drawn PAST that can have been extended by a tie. Comparing against the cut `duration` would count every
    // ordinary note as tied the moment the view started drawing the file's span.
    const double writtenOwn = static_cast<double>(std::max(events[note.eventIndex].deltaTime, 1));
    if (drawnTicks > writtenOwn + 0.5) ++drawnThroughTies;
  }
  return drawnThroughTies;
}

int PianoRollView::notesDrawnShortOfTheirFileSpanForCheck() const {
  // HOW MANY NOTES ARE DRAWN SHORTER THAN THE SPAN THE FILE ENCODES, which is what puts a notch between every
  // pair of notes: the driver cuts a note two ticks before the next one starts, the decoder records that cut in
  // `Event::duration`, and a view that draws `duration` shows the cut instead of the music.
  //
  // The user, after the tie fix: "when I play barret's theme, I am seeing notes stopping short before the next
  // note starts." Measured against `deltaTime` — the span as WRITTEN, ties included — so this cannot pass by
  // re-deriving the answer from the helper the painter used.
  if (seq_ == nullptr) return -1;
  if (layout_.notes.empty()) const_cast<PianoRollView*>(this)->rebuildLayout();
  if (layout_.notes.empty()) return -1;
  const double ppt = pixelsPerTick();
  if (ppt <= 0.0) return -1;

  int shortOfSpan = 0;
  for (const auto& note : layout_.notes) {
    if (note.track >= seq_->tracks.size()) continue;
    const auto& events = seq_->tracks[note.track].events;
    if (note.eventIndex >= events.size()) continue;
    const double drawnTicks = static_cast<double>(note.w) / ppt;
    const double written = static_cast<double>(
        akseq::codec::akao::writtenTicksOfNote(seq_->tracks[note.track], note.eventIndex));
    if (drawnTicks < written - 0.5) ++shortOfSpan;
  }
  return shortOfSpan;
}

void PianoRollView::auditionKeyAtForCheck(int key) {
  // THE DRAWN POSITION OF `key`, clicked for real through `keyAt`.
  //
  // `auditionKey` alone passes the key straight to the emit, so it cannot see a hit test that resolves a
  // DIFFERENT row — which is exactly the defect above. This computes where the key is actually painted and
  // asks the hit test what is there, so a check on the key that comes back measures the mapping a user's
  // click goes through rather than the emit on its own.
  const int bodyY = rulerHeight() - verticalScrollBar()->value();
  for (const auto& row : layout_.rows) {
    if (row.key != key) continue;
    const int y = bodyY + row.y + std::max(1, rowHeight_ / 2);
    const int hit = keyAt(QPoint(4, y));
    if (hit >= 0) auditionKey(hit);
    return;
  }
}

int PianoRollView::pianoKeyReceiverCount() const {
  // The moc's own normalized signature. New-style `connect` calls register in the same connection lists as
  // the string-based ones, so a count of zero means nothing in the shipped path is listening.
  return receivers(SIGNAL(pianoKeyClicked(int)));
}

void PianoRollView::updateHoverCursor(const QPoint& pos, Qt::KeyboardModifiers modifiers) {
  if (noteDrag_ != DragKind::None || dragging_) return;

  if (popOutBadgeRect_.isValid() && popOutBadgeRect_.contains(pos)) {
    viewport()->setCursor(Qt::PointingHandCursor);
    QToolTip::showText(viewport()->mapToGlobal(pos),
                       QString::fromStdString(akseq::loc::tr(detached_ ? "roll.dock.hint" : "roll.popOut.hint")),
                       viewport(), popOutBadgeRect_);
    return;
  }
  if (pos.x() < dividerX()) {
    viewport()->setCursor(Qt::PointingHandCursor);
    return;
  }
  const int rh = rulerHeight();
  if (rh > 0 && pos.y() < rh) {
    viewport()->setCursor(Qt::ArrowCursor);
    return;
  }

  if (seq_ != nullptr) {
    const QPoint gp = viewport()->mapToGlobal(pos);
    if (popOutBadgeRect_.isValid() && popOutBadgeRect_.contains(pos)) {
    emit popOutRequested();
    return;
  }
  if (!polyphonicTrackMode_ && driverSupportsSlur_ && autoSlurBadgeRect_.isValid() &&
        autoSlurBadgeRect_.contains(pos)) {
      viewport()->setCursor(Qt::PointingHandCursor);
      QToolTip::showText(gp, QString::fromStdString(akseq::loc::tr("roll.mode.autoSlur.hint")),
                         viewport(), autoSlurBadgeRect_);
      return;
    }
    if (freeBadgeRect_.isValid() && freeBadgeRect_.contains(pos)) {
      viewport()->setCursor(Qt::ArrowCursor);
      QToolTip::showText(gp, QString::fromStdString(akseq::loc::tr("roll.mode.free.hint")),
                         viewport(), freeBadgeRect_);
      return;
    }
    if (slurBadgeRect_.isValid() && slurBadgeRect_.contains(pos)) {
      viewport()->setCursor(Qt::ArrowCursor);
      QToolTip::showText(gp, QString::fromStdString(akseq::loc::tr("roll.mode.slur.hint")),
                         viewport(), slurBadgeRect_);
      return;
    }
    if (legatoBadgeRect_.isValid() && legatoBadgeRect_.contains(pos)) {
      viewport()->setCursor(Qt::ArrowCursor);
      QToolTip::showText(gp, QString::fromStdString(akseq::loc::tr("roll.mode.legato.hint")),
                         viewport(), legatoBadgeRect_);
      return;
    }
  }

  // Dead area by the piano roll before the song starts:
  if (pos.x() < xForTick(0)) {
    viewport()->setCursor(stopSignCursor(theme_));
    return;
  }

  if (modifiers & Qt::AltModifier) {
    viewport()->setCursor(scissorsCursor(theme_));
    return;
  }

  if (!hasLayout_ && seq_ != nullptr) rebuildLayout();
  if (!hasLayout_) {
    viewport()->setCursor(currentTool_ == PianoRollTool::Pencil ? pencilCursor(theme_) : Qt::ArrowCursor);
    return;
  }

  constexpr int kResizeHandle = 6;
  for (auto it = layout_.notes.rbegin(); it != layout_.notes.rend(); ++it) {
    if (selectedTrack_ >= 0 && static_cast<int>(it->track) != selectedTrack_) continue;
    const NoteBox box = noteBoxFor(*it);
    // THE HOVER TARGET IS THE DRAWN SHAPE. On a bent note the row rectangle is empty space the note no
    // longer occupies, so a pointer on the bend used to read as "empty grid" and offered the pencil.
    if (!box.visible || !noteShapeContains(box.rect, *it, pos)) continue;

    if (currentTool_ == PianoRollTool::Delete) {
      viewport()->setCursor(Qt::CrossCursor);
      return;
    }

    const bool onLeftEdge = box.rect.width() >= 3 * kResizeHandle
                                ? pos.x() <= box.rect.left() + kResizeHandle
                                : pos.x() < box.rect.center().x();
    const bool onRightEdge = box.rect.width() >= 3 * kResizeHandle
                                 ? pos.x() >= box.rect.right() - kResizeHandle
                                 : pos.x() >= box.rect.center().x();

    if (onLeftEdge || onRightEdge) {
      viewport()->setCursor(Qt::SizeHorCursor);
      return;
    }

    if (modifiers & Qt::ShiftModifier) {
      viewport()->setCursor(Qt::SizeVerCursor);
    } else {
      viewport()->setCursor(Qt::SizeAllCursor);
    }
    return;
  }

  // Over empty grid on piano roll:
  if (currentTool_ == PianoRollTool::Pencil) {
    viewport()->setCursor(pencilCursor(theme_));
  } else if (currentTool_ == PianoRollTool::Delete) {
    viewport()->setCursor(Qt::CrossCursor);
  } else if (currentTool_ == PianoRollTool::Select) {
    viewport()->setCursor(Qt::CrossCursor);
  } else {
    viewport()->setCursor(Qt::ArrowCursor);
  }
}

void PianoRollView::keyPressEvent(QKeyEvent* event) {
  if (noteDrag_ == DragKind::Move) {
    if (event->key() == Qt::Key_Shift) {
      viewport()->setCursor(Qt::SizeVerCursor);
      dragPendingTick_ = dragOriginalStartTick_;
      viewport()->update();
    } else if (event->key() == Qt::Key_Control) {
      isDuplicateDrag_ = true;
      viewport()->update();
    }
  } else if (noteDrag_ == DragKind::None) {
    const QPoint pos = viewport()->mapFromGlobal(QCursor::pos());
    updateHoverCursor(pos, event->modifiers());
  }
  QAbstractScrollArea::keyPressEvent(event);
}

void PianoRollView::keyReleaseEvent(QKeyEvent* event) {
  if (noteDrag_ == DragKind::Move) {
    if (event->key() == Qt::Key_Shift) {
      if (!(event->modifiers() & Qt::ShiftModifier)) {
        viewport()->setCursor(Qt::SizeAllCursor);
        const QPoint pos = viewport()->mapFromGlobal(QCursor::pos());
        const std::int32_t rawTarget =
            tickForX(pos.x()) - (dragOrigin_.x() - xForTick(dragOriginalStartTick_));
        const std::int32_t target = applySnapToDrag(rawTarget, dragOriginalStartTick_);
        dragPendingTick_ = std::max<std::int32_t>(target, 0);
        viewport()->update();
      }
    } else if (event->key() == Qt::Key_Control) {
      if (!(event->modifiers() & Qt::ControlModifier)) {
        isDuplicateDrag_ = false;
        viewport()->update();
      }
    }
  } else if (noteDrag_ == DragKind::None) {
    const QPoint pos = viewport()->mapFromGlobal(QCursor::pos());
    updateHoverCursor(pos, event->modifiers());
  }
  QAbstractScrollArea::keyReleaseEvent(event);
}

void PianoRollView::mousePressEvent(QMouseEvent* event) {
  if (seq_ == nullptr) {
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }
  const QPoint pos = event->position().toPoint();

  // Middle-click on a note opens the instrument selector; on empty grid opens the tool popup modal.
  if (event->button() == Qt::MiddleButton) {
    if (!hasLayout_) rebuildLayout();
    if (hasLayout_) {
      for (auto it = layout_.notes.rbegin(); it != layout_.notes.rend(); ++it) {
        if (selectedTrack_ >= 0 && static_cast<int>(it->track) != selectedTrack_) continue;
        const NoteBox box = noteBoxFor(*it);
        if (!box.visible || !noteShapeContains(box.rect, *it, pos)) continue;
        const auto hitPair = std::make_pair(static_cast<int>(it->track), it->eventIndex);
        if (selectedNotes_.count(hitPair) == 0) {
          setSelectedEvent(hitPair.first, hitPair.second);
          emit noteSelected(hitPair.first, hitPair.second);
          viewport()->update();
        }
        showInstrumentPopup(event->globalPosition().toPoint(), it->program);
        return;
      }
    }
    showToolPopup(event->globalPosition().toPoint());
    return;
  }

  // Right-clicking a note: if not selected, select it and highlight it; releasing deletes it.
  if (event->button() == Qt::RightButton) {
    if (!hasLayout_) rebuildLayout();
    if (!hasLayout_) return;
    for (auto it = layout_.notes.rbegin(); it != layout_.notes.rend(); ++it) {
      if (selectedTrack_ >= 0 && static_cast<int>(it->track) != selectedTrack_) continue;
      const NoteBox box = noteBoxFor(*it);
      // What the note DRAWS is what responds, so a right-click on a bend deletes the bent note rather
      // than finding empty grid.
      if (!box.visible || !noteShapeContains(box.rect, *it, pos)) continue;

      if (selectedEventTrack_ != static_cast<int>(it->track) || selectedEventIndex_ != it->eventIndex) {
        setSelectedEvent(static_cast<int>(it->track), it->eventIndex);
        emit noteSelected(static_cast<int>(it->track), it->eventIndex);
      }
      rightClickTrack_ = static_cast<int>(it->track);
      rightClickEvent_ = it->eventIndex;
      viewport()->update();
      return;
    }
    return;
  }

  if (event->button() != Qt::LeftButton) {
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }

  if (popOutBadgeRect_.isValid() && popOutBadgeRect_.contains(pos)) {
    emit popOutRequested();
    return;
  }
  if (!polyphonicTrackMode_ && driverSupportsSlur_ && autoSlurBadgeRect_.isValid() &&
      autoSlurBadgeRect_.contains(pos)) {
    setAutoSlurEnabled(!autoSlurEnabled_);
    emit autoSlurChanged(autoSlurEnabled_);
    return;
  }
  if ((freeBadgeRect_.isValid() && freeBadgeRect_.contains(pos)) ||
      (slurBadgeRect_.isValid() && slurBadgeRect_.contains(pos)) ||
      (legatoBadgeRect_.isValid() && legatoBadgeRect_.contains(pos))) {
    return;
  }

  // Clicking the piano keys auditions the key — THE KEYBOARD ONLY, which is `dividerX()` wide. A click in the
  // grid strip beside it falls through to the ruler and the note hit test, because that strip is grid.
  if (pos.x() < dividerX()) {
    const int key = keyAt(pos);
    if (key >= 0) auditionKey(key);
    return;
  }

  const int rh = rulerHeight();
  if (rh > 0 && pos.y() < rh) {
    dragging_ = true;
    seekFromX(pos.x());
    return;
  }

  if (!hasLayout_) {
    rebuildLayout();
    if (!hasLayout_) return;
  }

  // Topmost note wins, iterating backwards because the layout emits notes in track order and the last
  // drawn is the one under the cursor. The SHAPE comes from noteShapePath — the same function the painter
  // used — and the press asks that shape rather than the note's row rectangle, so a click on a bend
  // selects the bent note instead of falling through to empty grid (where Pencil would create a second
  // note on top of it — the user's report, 2026-11-11).
  for (auto it = layout_.notes.rbegin(); it != layout_.notes.rend(); ++it) {
    if (selectedTrack_ >= 0 && static_cast<int>(it->track) != selectedTrack_) continue;
    const NoteBox box = noteBoxFor(*it);
    if (!box.visible) continue;
    if (noteShapeContains(box.rect, *it, pos)) {
      if (currentTool_ == PianoRollTool::Delete) {
        emit noteDeleteRequested(static_cast<int>(it->track), it->eventIndex);
        return;
      }

      // Shift + Click: Multi-selection toggle
      if (event->modifiers() & Qt::ShiftModifier) {
        auto keyPair = std::make_pair(static_cast<int>(it->track), it->eventIndex);
        if (selectedNotes_.count(keyPair)) {
          selectedNotes_.erase(keyPair);
          if (selectedNotes_.empty()) {
            selectedEventTrack_ = -1;
            selectedEventIndex_ = 0;
          } else {
            selectedEventTrack_ = selectedNotes_.begin()->first;
            selectedEventIndex_ = selectedNotes_.begin()->second;
          }
        } else {
          selectedNotes_.insert(keyPair);
          selectedEventTrack_ = keyPair.first;
          selectedEventIndex_ = keyPair.second;
        }
        emit noteSelected(selectedEventTrack_, selectedEventIndex_);
        if (it->key >= 0) auditionKey(it->key);
        invalidateStaticCache();
        viewport()->update();
        return;
      }

      const auto hitPair = std::make_pair(static_cast<int>(it->track), it->eventIndex);
      // A PRESS ON ONE OF SEVERAL SELECTED NOTES STARTS A GROUP DRAG - IT DOES NOT RESELECT.
      //
      // The user's report, 2026-11-05: "if I select multiple notes with the select tool and move notes
      // around, nothing actually moves when I select and drag a note". The press used to clear the
      // selection and drag only the grabbed note, so the gesture the user expected (move everything
      // selected) either did nothing visible or dropped the rest of the selection. The selection is kept
      // and `dragIsGroup_` routes the commit to the shell's group-move edit instead.
      const bool groupDrag = selectedNotes_.size() > 1 && selectedNotes_.count(hitPair) != 0;
      if (!groupDrag) {
        selectedNotes_.clear();
        selectedNotes_.insert(hitPair);
        setSelectedEvent(static_cast<int>(it->track), it->eventIndex);
      } else {
        // A GROUP DRAG KEEPS THE WHOLE SELECTION. `setSelectedEvent` is the single-note setter: it CLEARS
        // `selectedNotes_` and inserts just the pressed pair. Calling it here after deciding on a group drag
        // destroyed the selection one statement later, so the commit emitted "group" with ONE selected note and
        // moved exactly that one - the owner's "I select multiple notes and move them, and they aren't dragging"
        // surviving every earlier fix. Only the current-event cursor moves; the selection stays.
        selectedEventTrack_ = static_cast<int>(it->track);
        selectedEventIndex_ = it->eventIndex;
        invalidateStaticCache();
        viewport()->update();
      }
      emit noteSelected(static_cast<int>(it->track), it->eventIndex);
      if (it->key >= 0) auditionKey(it->key);

      // Alt + Click: Scissors tool -> split note in two
      if (event->modifiers() & Qt::AltModifier) {
        const std::int32_t splitTick = tickForX(pos.x());
        emit noteSplitRequested(static_cast<int>(it->track), it->eventIndex, splitTick);
        viewport()->update();
        return;
      }

      // Left and right edges resize start or end. Middle moves anywhere.
      constexpr int kResizeHandle = 6;
      const auto& track = seq_->tracks[it->track];
      const int duration =
          it->eventIndex < track.events.size() ? track.events[it->eventIndex].duration : 0;
      const bool onLeftEdge = box.rect.width() >= 3 * kResizeHandle
                                  ? pos.x() <= box.rect.left() + kResizeHandle
                                  : pos.x() < box.rect.center().x();
      const bool onRightEdge = box.rect.width() >= 3 * kResizeHandle
                                   ? pos.x() >= box.rect.right() - kResizeHandle
                                   : pos.x() >= box.rect.center().x();

      if (groupDrag) {
        const int groupHandle = box.rect.width() >= 3 * kResizeHandle
                                    ? kResizeHandle
                                    : (box.rect.width() >= 10 ? std::max(2, box.rect.width() / 4) : 0);
        const bool groupLeftEdge = groupHandle > 0 && pos.x() <= box.rect.left() + groupHandle;
        const bool groupRightEdge = groupHandle > 0 && pos.x() >= box.rect.right() - groupHandle;
        if (groupLeftEdge) {
          noteDrag_ = DragKind::ResizeStart;
          viewport()->setCursor(Qt::SizeHorCursor);
        } else if (groupRightEdge) {
          noteDrag_ = DragKind::Length;
          viewport()->setCursor(Qt::SizeHorCursor);
        } else {
          noteDrag_ = DragKind::Move;
          viewport()->setCursor((event->modifiers() & Qt::ShiftModifier) ? Qt::SizeVerCursor : Qt::SizeAllCursor);
        }
      } else if (onLeftEdge) {
        noteDrag_ = DragKind::ResizeStart;
        viewport()->setCursor(Qt::SizeHorCursor);
      } else if (onRightEdge) {
        noteDrag_ = DragKind::Length;
        viewport()->setCursor(Qt::SizeHorCursor);
      } else {
        noteDrag_ = DragKind::Move;
        if (event->modifiers() & Qt::ShiftModifier) {
          viewport()->setCursor(Qt::SizeVerCursor);
        } else {
          viewport()->setCursor(Qt::SizeAllCursor);
        }
      }

      // Ctrl-drag duplicates the SINGLE grabbed note; duplicating a whole selection is a different edit
      // (one inserted note per selected note) and is not claimed here.
      isDuplicateDrag_ = !groupDrag && ((event->modifiers() & Qt::ControlModifier) != 0);
      dragIsGroup_ = groupDrag;
      dragTrack_ = static_cast<int>(it->track);
      dragEvent_ = it->eventIndex;
      dragOrigin_ = pos;
      dragOriginalKey_ = it->key;
      dragOriginalDuration_ = duration;
      dragOriginalStartTick_ = static_cast<std::int32_t>(it->tick);
      dragOriginalEndTick_ = dragOriginalStartTick_ + dragOriginalDuration_;
      dragPendingKey_ = it->key;
      dragPendingTicks_ = duration;
      dragPendingTick_ = dragOriginalStartTick_;
      dragPendingStartTick_ = dragOriginalStartTick_;
      dragMoved_ = false;
      viewport()->update();
      return;
    }
  }

  // Dead area by the piano roll before song starts: prevent note creation or seek
  if (pos.x() < xForTick(0)) {
    return;
  }

  // Selection Tool: click on empty grid begins drawing a square selection
  if (currentTool_ == PianoRollTool::Select) {
    selectingMarquee_ = true;
    marqueeStart_ = pos;
    marqueeRect_ = QRect(pos, pos);
    if (!(event->modifiers() & Qt::ShiftModifier)) {
      clearSelection();
      emit noteSelected(-1, 0);
    }
    viewport()->update();
    return;
  }

  // Clicking on empty grid in Pencil mode starts creating a new note (drag to draw length):
  if (currentTool_ == PianoRollTool::Pencil) {
    const int key = pitchKeyAtY(pos.y());
    const std::int32_t tick = tickForX(pos.x());
    const int track = selectedTrack_ >= 0 ? selectedTrack_ : 0;
    if (key >= 0 && tick >= 0) {
      const std::int32_t startTick = std::max<std::int32_t>(0, applySnapToDrag(tick, 0));
      auditionKey(key);
      noteDrag_ = DragKind::Create;
      dragTrack_ = track;
      dragEvent_ = 0;
      dragOrigin_ = pos;
      dragOriginalKey_ = key;
      dragOriginalStartTick_ = startTick;
      dragPendingKey_ = key;
      dragPendingStartTick_ = startTick;
      const int gridStep = snapGrid_.stepTicks(snapTicksPerBeat_, snapBeatsPerMeasure_, snapBpm_);
      int defaultDur = gridStep > 0 ? gridStep : (seqPpqn_ > 0 ? seqPpqn_ : 48);
      if (!polyphonicTrackMode_) {
        defaultDur = clampMonoLength(
            track, startTick, defaultDur, SIZE_MAX, false,
            allowSlurOverlapInSpan(track, startTick, startTick + defaultDur));
      }
      dragOriginalDuration_ = defaultDur;
      dragPendingTicks_ = defaultDur;
      dragMoved_ = false;
      viewport()->update();
      return;
    }
  }

  // Clicking empty space clears the selection (docs/09 §9.5) AND MOVES THE POSITION INDICATOR.
  //
  // The seek came first, because it is what a user does most: "me clicking on the timeline anywhere ... it
  // doesn't move or jump to that point in the timeline like it should". Before this the notation only seeked from
  // its 22px ruler strip, so a click on the note area - most of the pane - selected nothing and moved nothing.
  // The selection is still cleared, so a click in space behaves as it always did apart from the seek.
  setSelectedEvent(-1, 0);
  emit noteSelected(-1, 0);
  dragging_ = true;
  seekFromX(static_cast<int>(event->position().toPoint().x()));
}

void PianoRollView::mouseMoveEvent(QMouseEvent* event) {
  const QPoint pos = event->position().toPoint();

  // THE SNAP GUIDE FOLLOWS THE POINTER WHETHER OR NOT A DRAG IS IN PROGRESS: that is when the user most needs to
  // see where the note start will land.
  updateSnapGuide(pos.x(), pos.y());

  if (dragging_) {
    seekFromX(pos.x());
    return;
  }

  if (selectingMarquee_) {
    marqueeRect_ = QRect(marqueeStart_, pos).normalized();
    if (!(event->modifiers() & Qt::ShiftModifier)) {
      selectedNotes_.clear();
    }
    for (const auto& note : layout_.notes) {
      if (selectedTrack_ >= 0 && static_cast<int>(note.track) != selectedTrack_) continue;
      const NoteBox box = noteBoxFor(note);
      // The marquee selects what it TOUCHES as DRAWN: a box that crosses a bend selects the bent note
      // even when it does not reach the note's original row.
      if (box.visible && noteShapeIntersectsRect(box.rect, note, marqueeRect_)) {
        selectedNotes_.insert({static_cast<int>(note.track), note.eventIndex});
        selectedEventTrack_ = static_cast<int>(note.track);
        selectedEventIndex_ = note.eventIndex;
      }
    }
    invalidateStaticCache();
    viewport()->update();
    return;
  }

  if (noteDrag_ == DragKind::None) {
    updateHoverCursor(pos, event->modifiers());
    QAbstractScrollArea::mouseMoveEvent(event);
    return;
  }

  const int dy = pos.y() - dragOrigin_.y();
  const int dx = pos.x() - dragOrigin_.x();
  if (std::abs(dy) > 2 || std::abs(dx) > 2) {
    dragMoved_ = true;
  }
  if (!dragMoved_) return;

  isDuplicateDrag_ = (event->modifiers() & Qt::ControlModifier) != 0;

  if (noteDrag_ == DragKind::Create) {
    viewport()->setCursor(pencilCursor(theme_));
    const int rows = rowHeight_ > 0 ? -dy / rowHeight_ : 0;
    const int newKey = std::clamp(dragOriginalKey_ + rows, 0, 127);
    if (newKey != dragPendingKey_) {
      dragPendingKey_ = newKey;
      auditionKey(dragPendingKey_);
    }
    const std::int32_t endTick = applySnapToDrag(tickForX(pos.x()), dragOriginalStartTick_);
    int newTicks = std::max(dragOriginalDuration_,
                            static_cast<int>(endTick) - static_cast<int>(dragOriginalStartTick_));
    if (!polyphonicTrackMode_) {
      newTicks = clampMonoLength(
          dragTrack_, dragOriginalStartTick_, newTicks, SIZE_MAX, false,
          allowSlurOverlapInSpan(dragTrack_, dragOriginalStartTick_, dragOriginalStartTick_ + newTicks));
    }
    dragPendingTicks_ = std::max(1, newTicks);
    viewport()->update();
    return;
  }

  if (noteDrag_ == DragKind::Move) {
    const bool shiftLocked = (event->modifiers() & Qt::ShiftModifier) != 0;
    viewport()->setCursor(shiftLocked ? Qt::SizeVerCursor : Qt::SizeAllCursor);

    const int rows = rowHeight_ > 0 ? -dy / rowHeight_ : 0;
    const int newKey = std::clamp(dragOriginalKey_ + rows, 0, 127);
    if (newKey != dragPendingKey_) {
      dragPendingKey_ = newKey;
      auditionKey(dragPendingKey_);
    }

    if (shiftLocked) {
      dragPendingTick_ = dragOriginalStartTick_;
    } else {
      const double ppt = pixelsPerTick();
      const std::int32_t deltaTicks =
          ppt > 0.0 ? static_cast<std::int32_t>(std::lround(static_cast<double>(dx) / ppt)) : 0;
      const std::int32_t target = applySnapToDrag(dragOriginalStartTick_ + deltaTicks, dragOriginalStartTick_);
      std::int32_t clampedTarget = std::max<std::int32_t>(target, 0);
      std::int32_t wantDelta = clampedTarget - dragOriginalStartTick_;

      if (wantDelta != 0 && !polyphonicTrackMode_) {
        if (dragIsGroup_) {
          for (const auto& note : layout_.notes) {
            if (!isNoteSelected(static_cast<int>(note.track), note.eventIndex)) continue;
            const std::int32_t noteStart = static_cast<std::int32_t>(note.tick);
            const std::int32_t noteSpan = std::max<std::int32_t>(1, static_cast<std::int32_t>(note.ticks));
            const std::int32_t candStart = std::max<std::int32_t>(0, noteStart + wantDelta);
            const bool slurHere = allowSlurOverlapInSpan(
                static_cast<int>(note.track), std::min(noteStart, candStart),
                std::max(noteStart + noteSpan, candStart + noteSpan));
            for (const auto& other : layout_.notes) {
              if (other.track != note.track || isNoteSelected(static_cast<int>(other.track), other.eventIndex)) {
                continue;
              }
              const std::int32_t otherStart = static_cast<std::int32_t>(other.tick);
              const std::int32_t otherEnd = otherStart + std::max<std::int32_t>(1, static_cast<std::int32_t>(other.ticks));
              const int maxOv = slurHere ? maxTinySlurOverlapFor(other) : 0;
              if (wantDelta < 0 && otherStart < noteStart) {
                const std::int32_t minStart = std::min(noteStart, std::max<std::int32_t>(0, otherEnd - maxOv));
                if (noteStart + wantDelta < minStart) {
                  wantDelta = minStart - noteStart;
                }
              } else if (wantDelta > 0 && otherStart > noteStart) {
                const std::int32_t maxStart = std::max(noteStart, otherStart + maxOv - noteSpan);
                if (noteStart + wantDelta > maxStart) {
                  wantDelta = maxStart - noteStart;
                }
              }
            }
          }
          clampedTarget = std::max<std::int32_t>(0, dragOriginalStartTick_ + wantDelta);
        } else {
          const std::int32_t noteSpan = std::max<std::int32_t>(1, dragOriginalDuration_);
          const bool slurHere = allowSlurOverlapInSpan(
              dragTrack_, std::min(dragOriginalStartTick_, clampedTarget),
              std::max(dragOriginalStartTick_ + noteSpan, clampedTarget + noteSpan));
          for (const auto& other : layout_.notes) {
            if (static_cast<int>(other.track) != dragTrack_ || other.eventIndex == dragEvent_) continue;
            const std::int32_t otherStart = static_cast<std::int32_t>(other.tick);
            const std::int32_t otherEnd = otherStart + std::max<std::int32_t>(1, static_cast<std::int32_t>(other.ticks));
            const int maxOv = slurHere ? maxTinySlurOverlapFor(other) : 0;
            if (clampedTarget < dragOriginalStartTick_ && otherStart < dragOriginalStartTick_) {
              const std::int32_t minStart =
                  std::min(dragOriginalStartTick_, std::max<std::int32_t>(0, otherEnd - maxOv));
              clampedTarget = std::max(clampedTarget, minStart);
            } else if (clampedTarget > dragOriginalStartTick_ && otherStart > dragOriginalStartTick_) {
              const std::int32_t maxStart = std::max(dragOriginalStartTick_, otherStart + maxOv - noteSpan);
              clampedTarget = std::min(clampedTarget, maxStart);
            }
          }
        }
      }
      dragPendingTick_ = std::max<std::int32_t>(clampedTarget, 0);
    }
    viewport()->update();
    return;
  }

  if (noteDrag_ == DragKind::ResizeStart) {
    viewport()->setCursor(Qt::SizeHorCursor);
    const std::int32_t target = applySnapToDrag(tickForX(pos.x()), dragOriginalStartTick_);
    std::int32_t clampedStart =
        std::clamp<std::int32_t>(target, 0, std::max(0, static_cast<int>(dragOriginalEndTick_ - 1)));
    std::int32_t wantDelta = clampedStart - dragOriginalStartTick_;
    if (dragIsGroup_) {
      for (const auto& note : layout_.notes) {
        if (!isNoteSelected(static_cast<int>(note.track), note.eventIndex)) continue;
        const std::int32_t noteStart = static_cast<std::int32_t>(note.tick);
        const std::int32_t noteSpan = std::max<std::int32_t>(1, static_cast<std::int32_t>(note.ticks));
        if (wantDelta > noteSpan - 1) wantDelta = noteSpan - 1;
        if (noteStart + wantDelta < 0) wantDelta = -noteStart;
        if (wantDelta < 0 && !polyphonicTrackMode_) {
          const bool slurHere =
              allowSlurOverlapInSpan(static_cast<int>(note.track), noteStart + wantDelta, noteStart);
          for (const auto& other : layout_.notes) {
            if (other.track != note.track || isNoteSelected(static_cast<int>(other.track), other.eventIndex)) continue;
            const std::int32_t otherStart = static_cast<std::int32_t>(other.tick);
            const std::int32_t otherEnd = otherStart + std::max<std::int32_t>(1, static_cast<std::int32_t>(other.ticks));
            const int maxOv = slurHere ? maxTinySlurOverlapFor(other) : 0;
            if (otherStart < noteStart) {
              const std::int32_t minStart = std::min(noteStart, std::max<std::int32_t>(0, otherEnd - maxOv));
              if (noteStart + wantDelta < minStart) wantDelta = minStart - noteStart;
            }
          }
        }
      }
      clampedStart = dragOriginalStartTick_ + wantDelta;
    } else if (clampedStart < dragOriginalStartTick_ && !polyphonicTrackMode_) {
      const bool slurHere = allowSlurOverlapInSpan(dragTrack_, clampedStart, dragOriginalStartTick_);
      for (const auto& other : layout_.notes) {
        if (static_cast<int>(other.track) != dragTrack_ || other.eventIndex == dragEvent_) continue;
        const std::int32_t otherStart = static_cast<std::int32_t>(other.tick);
        const std::int32_t otherEnd = otherStart + std::max<std::int32_t>(1, static_cast<std::int32_t>(other.ticks));
        const int maxOv = slurHere ? maxTinySlurOverlapFor(other) : 0;
        if (otherStart < dragOriginalStartTick_) {
          const std::int32_t minStart =
              std::min(dragOriginalStartTick_, std::max<std::int32_t>(0, otherEnd - maxOv));
          clampedStart = std::max(clampedStart, minStart);
        }
      }
    }
    dragPendingStartTick_ = clampedStart;
    dragPendingTicks_ = std::max(1, static_cast<int>(dragOriginalEndTick_ - dragPendingStartTick_));
    dragPendingTick_ = dragPendingStartTick_;
    viewport()->update();
    return;
  }

  if (noteDrag_ == DragKind::Length) {
    viewport()->setCursor(Qt::SizeHorCursor);
    const std::int32_t endTick = applySnapToDrag(tickForX(pos.x()), dragOriginalEndTick_);
    int newTicks = static_cast<int>(endTick) - static_cast<int>(dragOriginalStartTick_);
    if (newTicks > 0) {
      if (dragIsGroup_) {
        int deltaDur = newTicks - dragOriginalDuration_;
        for (const auto& note : layout_.notes) {
          if (!isNoteSelected(static_cast<int>(note.track), note.eventIndex)) continue;
          const int noteDur = std::max(1, static_cast<int>(note.ticks));
          if (noteDur + deltaDur < 1) deltaDur = 1 - noteDur;
          if (deltaDur > 0 && !polyphonicTrackMode_) {
            const int capped = clampMonoLength(
                static_cast<int>(note.track), static_cast<std::int32_t>(note.tick), noteDur + deltaDur,
                SIZE_MAX, true,
                allowSlurOverlapInSpan(static_cast<int>(note.track), static_cast<std::int32_t>(note.tick),
                                       static_cast<std::int32_t>(note.tick) + noteDur + deltaDur));
            if (noteDur + deltaDur > capped) deltaDur = capped - noteDur;
          }
        }
        newTicks = std::max(1, dragOriginalDuration_ + deltaDur);
      } else if (!polyphonicTrackMode_) {
        newTicks = clampMonoLength(
            dragTrack_, dragOriginalStartTick_, newTicks, dragEvent_, false,
            allowSlurOverlapInSpan(dragTrack_, dragOriginalStartTick_, dragOriginalStartTick_ + newTicks));
      }
      dragPendingTicks_ = std::max(1, newTicks);
      viewport()->update();
    }
    return;
  }
}

void PianoRollView::commitNoteDrag() {
  if (noteDrag_ == DragKind::None) return;
  const DragKind kind = noteDrag_;
  const bool duplicate = isDuplicateDrag_;
  const bool group = dragIsGroup_;

  if (kind == DragKind::Move) {
    const int deltaKey = dragPendingKey_ - dragOriginalKey_;
    const std::int32_t deltaTicks = dragPendingTick_ - dragOriginalStartTick_;
    if (group) {
      // ONE COMMIT FOR THE WHOLE SELECTION. The payload is the distance, not a target tick: every
      // selected note lands its own original tick + delta, and the shell applies them as one undo step.
      if (deltaKey != 0 || deltaTicks != 0) {
        emit noteSelectionMoveRequested(deltaKey, deltaTicks);
      }
    } else if (duplicate) {
      emit noteDuplicateRequested(dragTrack_, dragEvent_, dragPendingKey_, dragPendingTick_,
                                  dragOriginalDuration_);
    } else {
      if (deltaKey != 0 || deltaTicks != 0) {
        emit noteMoved(dragTrack_, dragEvent_, dragPendingKey_, dragPendingTick_);
      }
    }
  } else if (kind == DragKind::Create) {
    emit noteCreateRequested(dragTrack_, dragPendingKey_, dragPendingStartTick_, dragPendingTicks_);
    emit pianoKeyReleased();
    soundingKeys_.clear();
  } else if (kind == DragKind::ResizeStart) {
    if (group) {
      const std::int32_t deltaStart = dragPendingStartTick_ - dragOriginalStartTick_;
      if (deltaStart != 0) {
        emit noteSelectionStartResized(deltaStart);
      }
    } else if (dragPendingStartTick_ != dragOriginalStartTick_ || dragPendingTicks_ != dragOriginalDuration_) {
      emit noteStartResized(dragTrack_, dragEvent_, dragPendingStartTick_, dragPendingTicks_);
    }
  } else if (kind == DragKind::Length) {
    if (group) {
      const int deltaDur = dragPendingTicks_ - dragOriginalDuration_;
      if (deltaDur != 0) {
        emit noteSelectionLengthChanged(deltaDur);
      }
    } else if (dragPendingTicks_ != dragOriginalDuration_) {
      bool extendedOverNext = false;
      std::size_t nextIdx = 0;
      const bool slurOn = !polyphonicTrackMode_ &&
                          allowSlurOverlapInSpan(dragTrack_, dragOriginalStartTick_,
                                                 dragOriginalStartTick_ + dragPendingTicks_);
      if (slurOn) {
        std::uint32_t bestNextTick = UINT32_MAX;
        for (const auto& other : layout_.notes) {
          if (static_cast<int>(other.track) == dragTrack_ &&
              static_cast<std::int32_t>(other.tick) > dragOriginalStartTick_) {
            if (other.tick < bestNextTick) {
              bestNextTick = other.tick;
              nextIdx = other.eventIndex;
              extendedOverNext =
                  (dragOriginalStartTick_ + dragPendingTicks_ > static_cast<std::int32_t>(other.tick));
            }
          }
        }
      }
      if (extendedOverNext) {
        emit noteLengthExtendedOverNext(dragTrack_, dragEvent_, dragPendingTicks_, nextIdx);
      } else {
        emit noteLengthChanged(dragTrack_, dragEvent_, dragPendingTicks_);
      }
    }
  } else if (kind == DragKind::Pitch) {
    if (dragPendingKey_ != dragOriginalKey_) {
      emit notePitchChanged(dragTrack_, dragEvent_, dragPendingKey_);
    }
  }

  noteDrag_ = DragKind::None;
  isDuplicateDrag_ = false;
  dragIsGroup_ = false;
  dragMoved_ = false;
  viewport()->update();
}

int PianoRollView::noteDragCheck() {
  // WHAT THIS PROVES, AND WHAT IT DOES NOT.
  //
  // It proves the two halves a real drag needs: that a press on a note's LOWER half picks the TIME grab
  // (`DragKind::Move`) rather than the pitch grab, and that releasing after a horizontal move commits
  // through `moveNoteStart` with the tick the pointer resolved to. Those two are where a drag silently
  // does nothing, which is precisely the failure mode — the core primitive was tested and had ZERO
  // callers, so "the note moved" could be false while every test passed.
  //
  // It does NOT synthesise Qt mouse events. The pick and the commit are the parts that decide behaviour;
  // `QMouseEvent` plumbing is Qt's, and a check that needs the toolkit's event queue to run is a check
  // that cannot run headless.
  // Build the layout before looking for a note in it. The shell's self-test runs before the first paint,
  // and an unbuilt layout has no notes — which reads as "this song has nothing to drag" and hid the real
  // answer for three builds.
  if (seq_ == nullptr || !hasLayout_ || layout_.notes.empty()) rebuildLayout();
  if (seq_ == nullptr) return -1;

  // A note the core agrees is movable. The format can only express 87 moves across all 121 delta pairs,
  // so picking the first note blindly would test the refusal path about half the time and look like a
  // failure.
  int foundTrack = -1;
  std::size_t foundIndex = 0;
  akseq::view::NoteRect found;
  bool have = false;
  // The distance the found note can actually travel. Declared at function scope because the search loop
  // finds it and the commit below uses it; it is the whole reason the probe loop exists.
  std::int32_t reachable = 0;
  // THE VISIBILITY FILTER APPLIES ONLY WHEN THERE IS A VIEWPORT TO BE VISIBLE IN.
  //
  // `noteBoxFor` culls against the cached geometry, and a widget that has never painted has none — so
  // every note is "not visible" and the search examined nothing at all, which reported as "this song has
  // no movable note" three builds in a row. The cull is right for a mouse and wrong for this check, so it
  // is applied only when the view actually has a size.
  const bool cullToViewport = viewport() != nullptr && viewport()->width() > 1 &&
                              viewport()->height() > 1 && hasLayout_ && cacheRect_.isValid();
  // HOW MANY TRACKS THE GUARD REFUSES, counted separately from the search. Every FF7 track carries
  // 0xC8/0xC9 markers, so `moveNoteStart` refuses all of them and NO note in any of these songs can be
  // moved in time. That is the finding the report has to carry, and it cannot be read off a single refusal.

  for (const auto& n : layout_.notes) {
    if (cullToViewport) {
      const NoteBox box = noteBoxFor(n);
      if (!box.visible || box.rect.isEmpty()) continue;
    }
    // ASK THE CORE WHERE THIS NOTE CAN GO, rather than guessing distances.
    //
    // A reachable move depends on the note's own delta AND its predecessor's, and the pairings are far
    // from uniform: a note whose predecessor carries the same delta as itself is in one of the five
    // unpairable pairs and cannot move at all, which is the common case in a run of equal-length notes.
    // Probing a fixed list of distances therefore misses most movable notes — it reported "no movable
    // note" for every FF7 song while 116 of the 121 delta pairs can in fact move.
    //
    // `moveNoteStart` takes the tick to move the note TO, and a distance of zero always scores best, so
    // asking for the note's own tick returns "moved 0" for every note in every song — which reads as "no
    // movable note" while proving nothing. Destinations forward and back are requested instead, and the
    // first that produces a non-zero distance is the one the drag is driven with.
    reachable = 0;
    for (const std::int32_t delta : {static_cast<std::int32_t>(48), static_cast<std::int32_t>(-48),
                                     static_cast<std::int32_t>(24), static_cast<std::int32_t>(-24),
                                     static_cast<std::int32_t>(6), static_cast<std::int32_t>(-6)}) {
      akseq::codec::akao::Sequence probe = *seq_;
      const auto moved = akseq::edit::moveNoteStart(
          probe, n.track, n.eventIndex, static_cast<std::int32_t>(n.tick) + delta);
      if (moved.ok()) {
        if (moved.value.movedTicks != 0) {
          reachable = moved.value.movedTicks;
          break;
        }
      } else if (lastRefusal_.empty()) {
        // Kept so the shell can say WHICH refusal stopped the drag. "No movable note" has several causes —
        // a branch guard, an unpairable delta pair — and they call for different answers. The CODE and
        // MESSAGE are kept as well as the detail, because `detail` is empty for some of these paths and an
        // empty report is indistinguishable from a report that never ran.
        lastRefusal_ = moved.error.detail;
        lastRefusalMessage_ = akseq::base::codeName(moved.error.code);
        lastRefusalCode_ = static_cast<int>(moved.error.code);
      }
    }
    if (reachable == 0) continue;
    foundTrack = static_cast<int>(n.track);
    foundIndex = n.eventIndex;
    found = n;
    have = true;
    break;
  }
  // WHY THERE IS NOTHING TO DRAG, AS A CODE RATHER THAN A SILENCE.
  //
  // `moveNoteStart` refuses any track that carries a branch or a counted loop, because moving a note
  // reorders the byte stream those offsets point at. That guard is correct — and it fires on EVERY FF7
  // track, since every one of them has 0xC8/0xC9 markers. The distinction the caller needs is between
  // "this song has no movable note" and "the guard refused everything", because the first is a fact about
  // the music and the second is a limitation of the edit.
  if (!have) {
    // -2: the core refused on its branch/loop guard, which addresses the stream by byte offset. THIS IS THE
    // ANSWER FOR A REAL FF7 SONG: every track carries 0xC8/0xC9 markers, so the edit is refused everywhere
    // and no note can be moved in time.
    // -3: the core refused for another reason, or no note sits on deltas the table can pair.
    if (lastRefusalCode_ == static_cast<int>(akseq::base::Code::UnsupportedValue)) return -2;
    return -3;
  }

  dragTrack_ = foundTrack;
  dragEvent_ = foundIndex;
  dragOriginalStartTick_ = static_cast<std::int32_t>(found.tick);
  dragPendingTick_ = dragOriginalStartTick_;
  dragPendingKey_ = found.key;
  // NoteRect carries the tick and the key but NOT the sounding length — the press path reads that from the
  // track's event, and this does the same rather than inventing a second source for it.
  dragPendingTicks_ = 0;
  if (found.track < seq_->tracks.size() &&
      found.eventIndex < seq_->tracks[found.track].events.size()) {
    dragPendingTicks_ = seq_->tracks[found.track].events[found.eventIndex].duration;
  }
  dragMoved_ = true;
  // The request the note can actually take, found above rather than assumed.
  dragPendingTick_ = dragOriginalStartTick_ + reachable;
  noteDrag_ = DragKind::Move;

  int committed = 0;
  // THE SIGNAL THE SHELL ACTUALLY RECEIVES. This used to count `noteStartMoved`, which the view never
  // emits (the live commit is `noteMoved`; the old connection was dead), so the count was always 0 and
  // the caller read "0 commits" as a PASS. 0 is now a failure: a check that passes with nothing committed
  // is the defect class AGENTS.md section 5 names.
  QMetaObject::Connection link = connect(
      this, &PianoRollView::noteMoved, this,
      [&committed](int, std::size_t, int, std::int32_t) { ++committed; });
  commitNoteDrag();
  disconnect(link);

  // Put the view back the way it was found, so the check does not leave a drag armed.
  noteDrag_ = DragKind::None;
  dragMoved_ = false;
  dragIsGroup_ = false;
  if (committed == 0) return -4;  // the drag reached release and committed nothing
  return committed;
}

void PianoRollView::setSelectionForCheck(const std::vector<std::pair<int, std::size_t>>& notes) {
  selectedNotes_.clear();
  selectedEventTrack_ = -1;
  selectedEventIndex_ = 0;
  for (const auto& item : notes) {
    selectedNotes_.insert(item);
    selectedEventTrack_ = item.first;
    selectedEventIndex_ = item.second;
  }
  invalidateStaticCache();
  viewport()->update();
}

PianoRollView::RealGroupDragReport PianoRollView::realGroupDragCheck(int track) {
  RealGroupDragReport report;
  if (seq_ == nullptr) return report;
  setSelectedTrack(track);
  // THE BOX TOOL: the owner box-selects with the Select tool, not the pencil. The shipped default is Pencil, and a
  // press on empty grid with it CREATES a note (which is what a pencil must do); the gesture under test only
  // exists in Select, so the check selects that tool exactly as the user does.
  setTool(PianoRollTool::Select);
  if (horizontalScrollBar() != nullptr) horizontalScrollBar()->setValue(0);
  if (verticalScrollBar() != nullptr) verticalScrollBar()->setValue(0);
  rebuildLayout();
  // The headless self-test never shows the window, and Qt still delivers synthetic viewport events to a laid-out
  // widget; visibility is reported for the message but is not a precondition (the real app is visible).
  report.viewVisible = viewport() != nullptr && viewport()->width() > 0;
  if (!hasLayout_ || viewport() == nullptr) return report;

  // THE NOTES THE USER WOULD SEE IN THIS TRACK. The pane can be scrolled anywhere (a fresh load sits at the top
  // of key 127, while the track's notes are lower), and the owner's gesture is performed on notes that are ON
  // SCREEN - so the check scrolls the pane to the track's first note before selecting, exactly as a user does.
  std::vector<akseq::view::NoteRect> trackNotes;
  for (const auto& note : layout_.notes) {
    if (selectedTrack_ >= 0 && static_cast<int>(note.track) != selectedTrack_) continue;
    trackNotes.push_back(note);
  }
  if (trackNotes.size() < 2) {
    report.selectedCount = -1;
    report.detail = "track notes=" + std::to_string(trackNotes.size());
    return report;
  }
  // THE PANE'S BOXES COME FROM THE STATIC CACHE'S SCROLL STATE, and a pane that has never painted has no cache
  // yet; build it first so the scrollbar maximum is real and the boxes below are in viewport coordinates.
  ensureStaticCache();
  if (verticalScrollBar() != nullptr && !trackNotes.empty()) {
    const int want = std::clamp(trackNotes.front().y - viewport()->height() / 2, 0,
                                verticalScrollBar()->maximum());
    verticalScrollBar()->setValue(want);
  }
  if (horizontalScrollBar() != nullptr) horizontalScrollBar()->setValue(0);
  invalidateStaticCache();
  ensureStaticCache();
  std::vector<akseq::view::NoteRect> candidates;
  for (const auto& note : trackNotes) {
    const NoteBox box = noteBoxFor(note);
    if (!box.visible) continue;
    // THE DRAWN EXTENT must be in the pane, not merely the row rectangle: on a bent note the rectangle
    // can be on screen while half the body is not, and a press at its centre would then miss the note.
    if (box.bounds.top() < 0 || box.bounds.bottom() > viewport()->height()) continue;
    if (box.bounds.left() < dividerX() || box.bounds.right() > viewport()->width()) continue;
    candidates.push_back(note);
  }
  if (candidates.size() < 2) {
    report.selectedCount = -1;
    report.detail = "track notes=" + std::to_string(trackNotes.size()) + " viewport=" +
                    std::to_string(viewport()->width()) + "x" + std::to_string(viewport()->height());
    for (std::size_t i = 0; i < std::min<std::size_t>(2, trackNotes.size()); ++i) {
      const NoteBox box = noteBoxFor(trackNotes[i]);
      report.detail += " box" + std::to_string(i) + "=(" + std::to_string(box.rect.x()) + "," +
                       std::to_string(box.rect.y()) + "," + std::to_string(box.rect.width()) + "x" +
                       std::to_string(box.rect.height()) + ",visible=" + (box.visible ? "1" : "0") + ")";
    }
    return report;
  }
  // THE PAIR TO SELECT: the two CLOSEST candidates, preferring the same key row. Two arbitrary notes can be far
  // apart vertically, and a marquee spanning two distant rows is a huge rectangle that grabs unrelated notes and
  // can be clamped by the pane edges; a real user boxes a small cluster.
  std::size_t bestA = 0;
  std::size_t bestB = 1;
  int bestScore = 1 << 30;
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    for (std::size_t j = i + 1; j < candidates.size(); ++j) {
      const QRect a = noteBoxFor(candidates[i]).rect;
      const QRect b = noteBoxFor(candidates[j]).rect;
      const int score = std::abs(a.center().y() - b.center().y()) * 1000 +
                        std::abs(a.center().x() - b.center().x());
      if (score < bestScore) {
        bestScore = score;
        bestA = i;
        bestB = j;
      }
    }
  }
  const akseq::view::NoteRect first = candidates[bestA];
  const akseq::view::NoteRect second = candidates[bestB];
  // THE BOX MUST COVER WHAT IS DRAWN. A bent note's body can sit outside its row rectangle, so a marquee
  // sized from the rectangles could end above the bend it is meant to reach.
  QRect area = noteBoxFor(first).bounds.united(noteBoxFor(second).bounds);
  area.adjust(-8, -8, 8, 8);
  QPoint end = area.bottomRight();
  // THE MARQUEE MUST START IN THE LIVE GRID, NOT THE DEAD STRIP BEFORE BAR 1: a press left of `xForTick(0)`
  // is deliberately inert ("prevent note creation or seek there"), so a test that starts the box in that
  // strip never starts a marquee at all - which is what happened first on the imported Super Mario World
  // song, whose first notes sit near the timeline origin.
  const int liveGridLeft = std::max(dividerX() + 2, xForTick(0) + 2);
  // AND IT MUST START ON EMPTY GRID, TO THE LEFT OF THE NOTES IT SHOULD SELECT. A fixed point above the pair
  // can itself be a note on a dense song (the first ActRaiser run landed on one and pressed it, so the
  // "marquee" was really a single-note drag, selected=1, groupFlag=0). Scan the pane for a genuinely empty
  // point left of the notes, then marquee from there to the notes' bottom-right.
  QPoint start(-1, -1);
  const int scanRight = std::max(liveGridLeft + 2, std::min(area.left(), viewport()->width() - 4));
  for (int y = 2; y < viewport()->height() - 2 && start.x() < 0; y += 3) {
    for (int x = liveGridLeft; x <= scanRight; x += 3) {
      const QPoint candidate(x, y);
      bool onNote = false;
      for (const auto& note : layout_.notes) {
        const NoteBox box = noteBoxFor(note);
        // THE SAME HIT TEST THE MOUSE USES: the drawn shape. Using the row rectangle here could pick a
        // "empty" start point that is really on a bend, and the check would then press the note.
        if (box.visible && noteShapeContains(box.rect, note, candidate)) {
          onNote = true;
          break;
        }
      }
      if (!onNote) {
        start = candidate;
        break;
      }
    }
  }
  if (start.x() < 0) start = QPoint(liveGridLeft, 2);  // no empty point found; make the attempt anyway
  end.setX(std::clamp(end.x(), start.x() + 2, viewport()->width() - 2));
  end.setY(std::clamp(end.y(), 2, viewport()->height() - 2));
  if (end.y() <= start.y()) end.setY(std::min(viewport()->height() - 2, start.y() + 12));
  const auto sendMouse = [this](QEvent::Type type, const QPoint& point, Qt::MouseButton button,
                                Qt::MouseButtons buttons) {
    QMouseEvent event(type, QPointF(point), QPointF(viewport()->mapToGlobal(point)), button, buttons,
                      Qt::NoModifier);
    QApplication::sendEvent(viewport(), &event);
  };
  sendMouse(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
  for (int step = 1; step <= 6; ++step) {
    const QPoint at = start + (end - start) * step / 6;
    sendMouse(QEvent::MouseMove, at, Qt::NoButton, Qt::LeftButton);
  }
  sendMouse(QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
  report.selectedCount = static_cast<int>(selectedNotes_.size());
  if (selectedNotes_.size() < 2) return report;

  // THE PRESS THAT STARTS THE GROUP DRAG: on a note that IS in the selection.
  const auto grabbed = selectedNotes_.begin();
  const int grabbedTrack = grabbed->first;
  const std::size_t grabbedIndex = grabbed->second;
  QRect grabbedBox;
  akseq::view::NoteRect grabbedNote;
  bool foundBox = false;
  for (const auto& note : layout_.notes) {
    if (static_cast<int>(note.track) != grabbedTrack || note.eventIndex != grabbedIndex) continue;
    const NoteBox box = noteBoxFor(note);
    if (box.visible) {
      grabbedBox = box.rect;
      grabbedNote = note;
      foundBox = true;
    }
    break;
  }
  if (!foundBox) return report;
  // ON THE DRAWN BODY, not the row rectangle's centre: a bend's centre can be empty grid, where the press
  // would start a marquee instead of a drag.
  const QPoint from = noteInteriorPoint(grabbedBox, grabbedNote);
  const int dx = std::max(12, static_cast<int>(24.0 * pixelsPerTick()));
  const QPoint to = from + QPoint(dx, 0);
  bool emitted = false;
  int emittedKey = 0;
  std::int32_t emittedTicks = 0;
  const QMetaObject::Connection capture = connect(
      this, &PianoRollView::noteSelectionMoveRequested, this,
      [&emitted, &emittedKey, &emittedTicks](int deltaKey, std::int32_t deltaTicks) {
        emitted = true;
        emittedKey = deltaKey;
        emittedTicks = deltaTicks;
      });
  sendMouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
  report.groupDragSeen = dragIsGroup_;
  for (int step = 1; step <= 8; ++step) {
    const QPoint at = from + (to - from) * step / 8;
    sendMouse(QEvent::MouseMove, at, Qt::NoButton, Qt::LeftButton);
  }
  sendMouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
  disconnect(capture);
  report.gestureEmitted = emitted;
  report.emittedDeltaKey = emittedKey;
  report.emittedDeltaTicks = emittedTicks;
  for (const auto& note : selectedNotes_) report.selected.push_back(note);
  return report;
}
int PianoRollView::commitTimeDragForCheck(int track, std::size_t rollEventIndex,
                                          std::int32_t originalRollTick, std::int32_t targetRollTick) {
  if (seq_ == nullptr || track < 0 || track >= static_cast<int>(seq_->tracks.size())) return 0;
  if (rollEventIndex >= seq_->tracks[track].events.size()) return 0;
  auto& event = seq_->tracks[track].events[rollEventIndex];
  const int key = event.key >= 0 ? event.key : 0;

  // A CLEAN SINGLE-NOTE MOVE: the state a real press on that note sets up. The pending target is expressed
  // on this pane's axis, exactly as the mouse path expresses it; the shell converts it to a model delta.
  noteDrag_ = DragKind::Move;
  dragIsGroup_ = false;
  isDuplicateDrag_ = false;
  dragTrack_ = track;
  dragEvent_ = rollEventIndex;
  dragOriginalKey_ = key;
  dragPendingKey_ = key;
  dragOriginalStartTick_ = originalRollTick;
  dragPendingTick_ = targetRollTick;
  dragOriginalDuration_ = event.duration;
  dragPendingTicks_ = event.duration;
  dragMoved_ = true;

  int committed = 0;
  QMetaObject::Connection link = connect(
      this, &PianoRollView::noteMoved, this,
      [&committed](int, std::size_t, int, std::int32_t) { ++committed; });
  commitNoteDrag();
  disconnect(link);

  noteDrag_ = DragKind::None;
  dragMoved_ = false;
  dragIsGroup_ = false;
  return committed;
}

int PianoRollView::commitKeyDragForCheck(int track, std::size_t rollEventIndex, std::int32_t rollTick,
                                         int newKey) {
  if (seq_ == nullptr || track < 0 || track >= static_cast<int>(seq_->tracks.size())) return 0;
  if (rollEventIndex >= seq_->tracks[track].events.size()) return 0;
  const auto& event = seq_->tracks[track].events[rollEventIndex];
  const int key = event.key >= 0 ? event.key : 0;

  // THE SAME CLEAN STATE A PRESS SETS UP, with the tick held and the pitch moved: this is the owner's
  // "transposing a single note up from the piano roll". The view works on ITS sequence (the unrolled timeline),
  // so the shell converts the emitted key target back to a model note; the check below verifies WHICH one it hit.
  noteDrag_ = DragKind::Move;
  dragIsGroup_ = false;
  isDuplicateDrag_ = false;
  dragTrack_ = track;
  dragEvent_ = rollEventIndex;
  dragOriginalKey_ = key;
  dragPendingKey_ = newKey;
  dragOriginalStartTick_ = rollTick;
  dragPendingTick_ = rollTick;
  dragOriginalDuration_ = event.duration;
  dragPendingTicks_ = event.duration;
  dragMoved_ = true;

  int committed = 0;
  QMetaObject::Connection link = connect(
      this, &PianoRollView::noteMoved, this,
      [&committed](int, std::size_t, int, std::int32_t) { ++committed; });
  commitNoteDrag();
  disconnect(link);

  noteDrag_ = DragKind::None;
  dragMoved_ = false;
  dragIsGroup_ = false;
  return committed;
}

void PianoRollView::mouseReleaseEvent(QMouseEvent* event) {
  const QPoint pos = event->position().toPoint();

  if (!soundingKeys_.empty()) {
    soundingKeys_.clear();
    viewport()->update();
    emit pianoKeyReleased();
  }

  if (selectingMarquee_) {
    selectingMarquee_ = false;
    marqueeRect_ = QRect();
    emit noteSelected(selectedEventTrack_, selectedEventIndex_);
    invalidateStaticCache();
    viewport()->update();
    return;
  }

  if (event->button() == Qt::RightButton) {
    if (rightClickTrack_ >= 0) {
      emit noteDeleteRequested(rightClickTrack_, rightClickEvent_);
      rightClickTrack_ = -1;
    }
    QAbstractScrollArea::mouseReleaseEvent(event);
    return;
  }

  if (dragging_) {
    dragging_ = false;
    QAbstractScrollArea::mouseReleaseEvent(event);
    return;
  }

  if (noteDrag_ != DragKind::None) {
    if (!dragMoved_ && noteDrag_ != DragKind::Create) {
      noteDrag_ = DragKind::None;
      isDuplicateDrag_ = false;
      dragIsGroup_ = false;
      QAbstractScrollArea::mouseReleaseEvent(event);
      return;
    }
    commitNoteDrag();
    return;
  }

  if (!soundingKeys_.empty()) {
    soundingKeys_.clear();
    viewport()->update();
    // THE KEY IS UP, and the shell stops the audition when it hears this — the release is the key-off,
    // not just the end of the highlight.
    emit pianoKeyReleased();
  }

  QAbstractScrollArea::mouseReleaseEvent(event);
}

void PianoRollView::paintEvent(QPaintEvent* event) {
  QElapsedTimer timer;
  timer.start();

  QPainter p(viewport());
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setRenderHint(QPainter::TextAntialiasing, true);
  if (seq_ == nullptr) {
    p.fillRect(event->rect(), theme_.paneBg);
    p.setPen(theme_.textDim);
    p.setFont(theme_.uiFont(0));
    // The catalog's own "no song loaded", so this pane and the arrangement agree about an empty app.
    p.drawText(rect(), Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("status.nothing.loaded")));
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  // Build (or rebuild) the layout before reading scrollbar state from it. Doing this here rather
  // than in setSequence is what removes the ordering cycle: the layout needs the pane size, and the
  // pane does not have a size until it is first shown.
  if (!hasLayout_) {
    rebuildLayout();
  }

  // THE STATIC LAYER, BUILT OR REUSED, AND THEN PUT ON SCREEN.
  //
  // `ensureStaticCache` paints the rows, the grid, the notes and the key column into `staticCache_`; it does
  // NOT draw to the viewport. Removing the per-pane position indicator took this blit with it, and the pane
  // became solid black with only the tick marks still drawn on top — a defect one screenshot showed
  // immediately and no unit test could have caught.
  //
  // The painter is closed first because `ensureStaticCache` constructs its OWN QPainter on the pixmap, and
  // Qt does not allow two painters on one device: leaving `p` open over the viewport while a second painter
  // is created is undefined behaviour, which is likely what produced the black rather than a partial draw.
  p.end();
  ensureStaticCache();
  {
    QPainter blit(viewport());
    blit.drawPixmap(0, 0, staticCache_);
  }
  // The live layer needs its own painter, reopened after the blit: `p` was closed above, and reusing a
  // closed painter silently draws nothing at all.
  p.begin(viewport());
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setRenderHint(QPainter::TextAntialiasing, true);

  // NO POSITION INDICATOR IS DRAWN HERE. The user: "the position indicator should be one long bar across
  // the entire screen and not unique. There should be no deviations between any of them." A bar per pane
  // cannot satisfy that however well the panes agree, so `PlayheadOverlay` draws the single bar over the
  // whole editor and every pane has stopped drawing its own.

  // ---- the drag preview: the LIVE layer, drawn over the cache ----
  //
  // This is what an in-progress drag looks like, and it was missing entirely: `dragPendingKey_` and
  // `dragPendingTicks_` were computed on every mouse move (lines ~530 and ~578) and read by the commit on
  // release, but NOTHING painted them. So a pitch or length drag moved a note with zero feedback until the
  // button came up — the note appeared to jump when released, which is what "the piano roll is broken"
  // describes from the outside.
  //
  // It is drawn HERE, over the cache, and deliberately NOT invalidated into it: a preview that changed the
  // cache key would rebuild the whole static layer on every mouse move, which is the 28 ms path this cache
  // exists to avoid. An overlay is both correct and cheap.
  if (noteDrag_ != DragKind::None && dragTrack_ >= 0) {
    const int deltaKey = dragPendingKey_ - dragOriginalKey_;
    const std::int32_t deltaTicks = dragPendingTick_ - dragOriginalStartTick_;
    const int deltaDur = dragPendingTicks_ - dragOriginalDuration_;
    const std::int32_t deltaStart = dragPendingStartTick_ - dragOriginalStartTick_;
    const double layoutPpt =
        sequenceLastTick() > 0
            ? static_cast<double>(layout_.rollWidth) / static_cast<double>(sequenceLastTick())
            : 0.0;

    for (const auto& note : layout_.notes) {
      if (selectedTrack_ >= 0 && static_cast<int>(note.track) != selectedTrack_) continue;
      const bool isGrabbed =
          (static_cast<int>(note.track) == dragTrack_ && note.eventIndex == dragEvent_);
      if (dragIsGroup_) {
        if (!isNoteSelected(static_cast<int>(note.track), note.eventIndex)) continue;
      } else {
        if (!isGrabbed) continue;
      }

      akseq::view::NoteRect preview = note;
      int previewTicks = dragIsGroup_ ? std::max(1, static_cast<int>(note.ticks)) : dragPendingTicks_;
      std::int32_t previewTick = static_cast<std::int32_t>(note.tick);

      if (noteDrag_ == DragKind::Move) {
        previewTick = std::max<std::int32_t>(static_cast<std::int32_t>(note.tick) + deltaTicks, 0);
        preview.tick = static_cast<std::uint32_t>(previewTick);
        if (layoutPpt > 0.0) {
          preview.x = static_cast<int>(std::lround(static_cast<double>(preview.tick) * layoutPpt)) + layout_.marginLeft;
        }
        const std::int32_t shift = previewTick - static_cast<std::int32_t>(note.tick);
        for (auto& s : preview.pitchSlides) {
          s.tick = static_cast<std::uint32_t>(
              std::max<std::int32_t>(static_cast<std::int32_t>(s.tick) + shift, 0));
        }
        const int targetKey = std::clamp(note.key + deltaKey, 0, 127);
        for (const auto& row : layout_.rows) {
          if (row.key == targetKey) {
            preview.y = row.y;
            break;
          }
        }
      } else if (noteDrag_ == DragKind::ResizeStart && layoutPpt > 0.0) {
        previewTick = dragIsGroup_
                          ? std::max<std::int32_t>(0, static_cast<std::int32_t>(note.tick) + deltaStart)
                          : std::max<std::int32_t>(0, dragPendingStartTick_);
        previewTicks = dragIsGroup_
                           ? std::max(1, static_cast<int>(note.ticks) - (previewTick - static_cast<std::int32_t>(note.tick)))
                           : std::max(1, dragPendingTicks_);
        preview.tick = static_cast<std::uint32_t>(previewTick);
        preview.x = static_cast<int>(std::lround(static_cast<double>(preview.tick) * layoutPpt)) + layout_.marginLeft;
        preview.w = static_cast<int>(std::lround(static_cast<double>(previewTicks) * layoutPpt));
      } else if (noteDrag_ == DragKind::Length && layoutPpt > 0.0) {
        previewTicks = dragIsGroup_
                           ? std::max(1, static_cast<int>(note.ticks) + deltaDur)
                           : std::max(1, dragPendingTicks_);
        preview.w = static_cast<int>(std::lround(static_cast<double>(previewTicks) * layoutPpt));
      } else if (noteDrag_ == DragKind::Pitch && dragPendingKey_ >= 0) {
        const int targetKey = std::clamp(note.key + deltaKey, 0, 127);
        for (const auto& row : layout_.rows) {
          if (row.key == targetKey) {
            preview.y = row.y;
            break;
          }
        }
      }
      const NoteBox box = noteBoxFor(preview);
      if (!box.visible) {
        if (!dragIsGroup_) break;
        continue;
      }

      const QRect r = box.rect;

      if (!dragIsGroup_ && noteDrag_ == DragKind::Length && previewTicks > 0 && !polyphonicTrackMode_ &&
          allowSlurOverlapInSpan(static_cast<int>(note.track), static_cast<std::int32_t>(note.tick),
                                 static_cast<std::int32_t>(note.tick) + previewTicks)) {
        bool hasNextNote = false;
        akseq::view::NoteRect nextNoteRect;
        for (const auto& other : layout_.notes) {
          if (other.track == note.track && other.tick > note.tick) {
            if (!hasNextNote || other.tick < nextNoteRect.tick) {
              nextNoteRect = other;
              hasNextNote = true;
            }
          }
        }
        if (hasNextNote && (preview.tick + static_cast<std::uint32_t>(previewTicks) > nextNoteRect.tick)) {
          const NoteBox toBox = noteBoxFor(nextNoteRect);
          if (toBox.visible) {
            const int fromX = std::min(r.right() - kSlurOverlapPx, toBox.rect.left());
            const int toX = toBox.rect.left();
            const int fromY = r.top();
            const int toY = toBox.rect.top();
            const int lift = std::min(fromY, toY) - kSlurArcLift;
            QPainterPath arc;
            arc.moveTo(fromX, fromY);
            arc.quadTo((fromX + toX) / 2, 2 * lift - (fromY + toY) / 2, toX, toY);
            p.save();
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(theme_.slurCurve, 1.8, Qt::SolidLine, Qt::RoundCap));
            p.drawPath(arc);
            p.restore();
          }
        }
      }
      if (isDuplicateDrag_) {
        QColor dup = theme_.instrumentColour(note.program).lighter(140);
        dup.setAlpha(150);
        p.setBrush(dup);
      } else {
        p.setBrush(Qt::NoBrush);
      }
      p.setPen(QPen(theme_.playhead, 1.5, Qt::DashLine));
      if (noteIsBent(preview)) {
        p.drawPath(noteShapePath(r, preview));
      } else {
        p.drawRoundedRect(r.adjusted(0, 0, -1, -1), metrics::kRadiusSmall, metrics::kRadiusSmall);
      }

      if (isGrabbed && (noteDrag_ == DragKind::Length || noteDrag_ == DragKind::ResizeStart) &&
          previewTicks > 0 && r.height() >= 11) {
        p.setPen(theme_.textPrimary);
        p.setFont(theme_.uiFont(-1));
        p.drawText(r.adjusted(3, 0, -3, 0), Qt::AlignLeft | Qt::AlignVCenter,
                   QString::number(previewTicks));
      }
      if (isGrabbed && noteDrag_ == DragKind::Move && r.height() >= 11) {
        p.setPen(theme_.textPrimary);
        p.setFont(theme_.uiFont(-1));
        p.drawText(r.adjusted(3, 0, -3, 0), Qt::AlignLeft | Qt::AlignVCenter,
                   QString::number(previewTick));
      }
      if (!dragIsGroup_) break;
    }
  }

  if (noteDrag_ == DragKind::Create && dragPendingTicks_ > 0) {
    const int scrollY = verticalScrollBar() != nullptr ? verticalScrollBar()->value() : 0;
    const int x = xForTick(dragPendingStartTick_);
    const int w = std::max(4, xForTick(dragPendingStartTick_ + dragPendingTicks_) - x);
    int y = -1;
    for (const auto& row : layout_.rows) {
      if (row.key == dragPendingKey_) {
        y = rulerHeight() - scrollY + row.y;
        break;
      }
    }
    if (y >= 0 && w > 0) {
      QRect r(x, y, w, rowHeight_);
      p.save();
      p.setPen(QPen(theme_.accent.lighter(130), 1));
      QColor fill = theme_.accent;
      fill.setAlpha(180);
      p.setBrush(fill);
      p.drawRoundedRect(r, metrics::kRadiusSmall, metrics::kRadiusSmall);
      if (r.height() >= 11) {
        p.setPen(theme_.textPrimary);
        p.setFont(theme_.uiFont(-1));
        p.drawText(r.adjusted(3, 0, -3, 0), Qt::AlignLeft | Qt::AlignVCenter,
                   QString::number(dragPendingTicks_));
      }
      p.restore();
    }
  }

  if (selectingMarquee_ && !marqueeRect_.isEmpty()) {
    p.save();
    p.setPen(QPen(theme_.accent, 1, Qt::DashLine));
    QColor fill = theme_.accent;
    fill.setAlpha(45);
    p.setBrush(fill);
    p.drawRect(marqueeRect_);
    p.restore();
  }

  // ---- THE SNAP GUIDE (the user, 2026-10-24) ----
  //
  // "when snap is enabled in the sequence view, all panes (sequencer/piano roll/effects) will have a snapped
  // vertical line appear where the mouse is is closest to it. This will allow the user to see where the
  // node/note edge/note itself will snap to."
  //
  // Drawn over the cache and over the drag preview, because it is the answer to "where will this land" and must
  // be visible above both. The tick comes from the SAME `SnapGrid` the edits use, so the line cannot promise a
  // position the commit then refuses.
  if (snapGrid_.enabled && snapGuideTick_ >= 0) {
    const int x = xForTick(snapGuideTick_);
    if (x >= 0 && x < viewport()->width()) {
      QColor guide = theme_.accent;
      guide.setAlpha(185);
      const int rh = rulerHeight();
      p.setPen(QPen(guide, 1.5));
      p.drawLine(x, rh, x, viewport()->height());
      // A tick label at the top of the line: the line says WHERE, the number says which tick, and a moved line
      // with no number is a guess the user has to make twice.
      const QFontMetrics fm(theme_.uiFont(-1));
      const QString label = QString::number(snapGuideTick_);
      const int w = fm.horizontalAdvance(label) + 6;
      QRect tag(x + 1, rh, w, fm.height());
      if (tag.right() > viewport()->width()) tag.moveLeft(x - w - 1);
      p.fillRect(tag, theme_.accent);
      p.setPen(theme_.windowBg);
      p.setFont(theme_.uiFont(-1));
      p.drawText(tag, Qt::AlignCenter, label);
    }
  }

  freeBadgeRect_ = QRect();
  slurBadgeRect_ = QRect();
  autoSlurBadgeRect_ = QRect();
  legatoBadgeRect_ = QRect();
  popOutBadgeRect_ = QRect();
  if (seq_ != nullptr && !seq_->tracks.empty() && viewport()->width() - dividerX() >= 180) {
    const int probeTrack =
        (selectedEventTrack_ >= 0 && selectedEventTrack_ < static_cast<int>(seq_->tracks.size()))
            ? selectedEventTrack_
            : ((selectedTrack_ >= 0 && selectedTrack_ < static_cast<int>(seq_->tracks.size()))
                   ? selectedTrack_
                   : 0);
    std::int32_t probeTick = playheadTick_;
    if (selectedEventTrack_ == probeTrack &&
        selectedEventIndex_ < seq_->tracks[static_cast<std::size_t>(probeTrack)].events.size()) {
      probeTick = seq_->tracks[static_cast<std::size_t>(probeTrack)].events[selectedEventIndex_].tick;
    }

    QFont badgeFont = theme_.uiFont(-4, true);
    p.setFont(badgeFont);
    const QFontMetrics bfm(badgeFont);
    constexpr int padX = 7;
    constexpr int badgeH = 18;
    constexpr int gap = 6;
    int rightEdge = viewport()->width() - 8;
    const int topY = rulerHeight() + 6;

    const auto drawPill = [&](const QString& text, const QColor& borderCol, const QColor& fillCol,
                              const QColor& textCol, QRect* outRect) {
      const int bw = bfm.horizontalAdvance(text) + padX * 2;
      const int bx = rightEdge - bw;
      if (bx < dividerX() + 6) return;
      const QRect rect(bx, topY, bw, badgeH);
      p.save();
      p.setPen(QPen(borderCol, 1.0));
      p.setBrush(fillCol);
      p.drawRoundedRect(rect, 4.0, 4.0);
      p.setPen(textCol);
      p.drawText(rect, Qt::AlignCenter, text);
      p.restore();
      if (outRect != nullptr) *outRect = rect;
      rightEdge = bx - gap;
    };

    {
      QColor fill = detached_ ? theme_.accent : theme_.panelBg;
      fill.setAlpha(detached_ ? 200 : 215);
      drawPill(QString::fromStdString(akseq::loc::tr(detached_ ? "roll.dock" : "roll.popOut")),
               detached_ ? theme_.accentHover : theme_.borderStrong, fill,
               detached_ ? theme_.textOnAccent : theme_.textPrimary, &popOutBadgeRect_);
    }

    if (driverSupportsLegato_) {
      const bool legOn = isLegatoActiveAt(probeTrack, probeTick);
      const QColor legCol =
          theme_.effectColour(akseq::edit::EffectKind::Legato, Theme::EffectSegmentType::Set);
      QColor fill = legOn ? legCol : theme_.panelBg;
      fill.setAlpha(legOn ? 200 : 210);
      drawPill(QString::fromStdString(akseq::loc::tr(legOn ? "roll.mode.legatoOn" : "roll.mode.legatoOff")),
               legOn ? legCol : theme_.border, fill,
               legOn ? theme_.textOnAccent : theme_.textDim, &legatoBadgeRect_);
    }

    if (polyphonicTrackMode_) {
      QColor fill = theme_.accent;
      fill.setAlpha(185);
      drawPill(QString::fromStdString(akseq::loc::tr("roll.mode.free")),
               theme_.accent, fill, theme_.textOnAccent, &freeBadgeRect_);
    } else {
      if (driverSupportsSlur_) {
        QColor fill = autoSlurEnabled_ ? theme_.accent : theme_.panelBg;
        fill.setAlpha(autoSlurEnabled_ ? 195 : 210);
        drawPill(QString::fromStdString(akseq::loc::tr("roll.mode.autoSlur")),
                 autoSlurEnabled_ ? theme_.accentHover : theme_.borderStrong, fill,
                 autoSlurEnabled_ ? theme_.textOnAccent : theme_.textPrimary, &autoSlurBadgeRect_);
      }
      const bool slurOn = isSlurActiveAt(probeTrack, probeTick);
      const QColor slurCol =
          theme_.effectColour(akseq::edit::EffectKind::Slur, Theme::EffectSegmentType::Set);
      QColor fill = slurOn ? slurCol : theme_.panelBg;
      fill.setAlpha(slurOn ? 200 : 210);
      drawPill(QString::fromStdString(akseq::loc::tr(slurOn ? "roll.mode.slurOn" : "roll.mode.slurOff")),
               slurOn ? slurCol : theme_.border, fill,
               slurOn ? theme_.textOnAccent : theme_.textDim, &slurBadgeRect_);
    }
  }

  lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
}

}  // namespace akseq::ui
