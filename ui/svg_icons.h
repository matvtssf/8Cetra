// The SVG assets: the user's workbench-assigned icon replacements and the default background.
//
// WHY THIS FILE EXISTS. Every glyph in 8Cetra used to be drawn in code (ui/icons.h:1-9 records the reasons).
// The user then spent an evening assigning replacement SVGs to those glyphs through `tools/icon_workbench`,
// which stores each assignment as `tools/icon_workbench/svg/<icon-id>.svg`, authored with `currentColor` so
// the runtime theme still picks the colour. Their request (2026-10-24): *"I was assigning SVGs to icons, any
// chance we can install them?"* — installing means the app RENDERS those files instead of painting the glyph.
//
// THE SVG FILES ARE COMPILED IN (Qt resources, embedded from the top-level CMakeLists' one list), because an
// installed app with an external asset directory is one symlink, one packaging rule and one working
// directory away from losing its icons. Qt6::Svg is the renderer, the same one the workbench previewed with;
// QSvgRenderer is not linked on a kit without it — `svgAssetsAvailable()` then says so and every caller falls
// back to its painted glyph, so the application still builds and runs.
//
// COLOUR IS A PARAMETER, never baked into the file: the stored SVGs keep `currentColor`, and a legacy file
// that kept a hard-coded black (the four window controls came from an icon site) is recoloured here, because
// a black glyph on this shell's dark surfaces is an invisible glyph.
#pragma once

#include <QColor>
#include <QPixmap>
#include <QSize>
#include <QString>
#include <QStringList>

class QPainter;
class QRect;

namespace akseq::ui {

// True when this build carries Qt6::Svg and at least one embedded SVG. False turns every caller's SVG path
// off; the painted glyphs are then the whole icon set, exactly as before this file existed.
[[nodiscard]] bool svgAssetsAvailable();

// The ids this build embeds, sorted. An id is the workbench catalog id and the resource file stem: the
// glyph `sidebar.song_list` is `:/icons/sidebar.song_list.svg`. Exposed so a headless check can prove the
// assets reached the binary instead of trusting that they did.
[[nodiscard]] QStringList embeddedSvgIconIds();

// Whether `id` has an embedded replacement. Callers ask this so an unassigned glyph keeps its painted form
// rather than becoming an empty square.
[[nodiscard]] bool svgIconAvailable(const QString& id);

// `id`'s SVG rendered at `size` logical pixels in `colour`. The pixmap carries `dpr` as its device pixel
// ratio, so a 2x display gets a 2x render rather than an upscaled one. A null pixmap means "no such asset".
[[nodiscard]] QPixmap svgIconPixmap(const QString& id, const QColor& colour, int size, qreal dpr = 1.0);

// The default background (ui/maestro.svg, embedded as :/background/maestro.svg), rendered to fill `size`
// logical pixels while preserving the page's own aspect ratio. Null when the asset or Qt6::Svg is absent.
[[nodiscard]] QPixmap svgBackgroundPixmap(const QSize& size, qreal dpr = 1.0);

// THE DEFAULT BACKGROUND, PAINTED. `rect` is in the painter's current coordinate system (the widget's own
// logical pixels); the artwork is drawn at the asset's own subtle opacity and only on the NO-SONG body
// (the user, 2026-10-24: "ONLY shown on the background of when no song is loaded, not all the other tabs").
//
// PLACEMENT AND SIZE ARE THE USER'S: "enlarged" and "on the left side not middle (the words are making it
// look weird)". So the page is scaled up relative to the body height, bled a little off the left edge, and
// vertically centred — the centred "no song is loaded" sentences then sit beside it instead of on top of it.
// A caller does not re-decide the look: one function, one placement.
void paintSvgBackgroundLeft(QPainter& painter, const QRect& rect);

}  // namespace akseq::ui
