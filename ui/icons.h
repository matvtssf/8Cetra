// Sidebar icons: the user's workbench-assigned SVG when there is one, a glyph painted in code otherwise.
//
// WHY PAINTED AT ALL. Three reasons that all still matter here: the icons take the theme's colours, so the
// rail cannot drift out of the palette; there is no asset pipeline, so the tree stays portable and a HiDPI
// build needs no @2x copies; and there is no binary blob in the repository, which keeps the distribution
// rules in docs/06 §6.2 trivially satisfied.
//
// THE USER'S SWITCH (2026-10-24). They assigned replacement SVGs to selected glyphs through
// `tools/icon_workbench`, which stores `tools/icon_workbench/svg/<icon-id>.svg` with `currentColor`; the
// build embeds those files (top-level CMakeLists) and `ui/svg_icons.h` renders them. Every factory in
// `icons.cpp` therefore asks `svgIconAvailable(<id>)` FIRST and returns the SVG as a QIcon (1x + 2x), and
// only falls through to the painted drawing here when that id has no assignment. An unassigned glyph keeps
// exactly the painting it had before; a glyph with no workbench catalog item (Tracker, Sustain, Metronome)
// is painted always. The ids are the workbench catalog ids.
//
// These are silhouettes: one colour, no interior detail. At 18px in a rail that is what reads
// cleanly, and it is what every DAW's left rail does.

#pragma once

#include <QColor>
#include <QIcon>

namespace akseq::ui {

enum class SidebarIcon {
  SongList,     // a list
  Info,         // an info mark (circle with 'i')
  Instruments,  // a piano key
  Sequencer,    // note blocks on a grid
  Tracker,      // amiga tracker pattern columns grid
  Mml,          // a text cursor in a line
  Samples,      // a waveform
  // THE SCORE (SHEET MUSIC) TAB (docs/149): five staff lines with a notehead, the rail's own word for it.
  Score,
  Sustain,      // a piano sustain pedal (the Sustain tab)
  // THE GEAR THAT OPENS PREFERENCES, pinned to the BOTTOM of the rail rather than in the tab column:
  // it is not a view of the song, it is a property of the application, and the rail's own order is the
  // views'. The user asked for it by name — "add a gear icon at the bottom of the side bar".
  Gear,
  Songs = SongList,  // backwards compatibility
};

// `colour` is the glyph colour; the icon is generated at `size` logical pixels and carries the
// caller's device pixel ratio so it stays sharp on a scaled display.
[[nodiscard]] QIcon sidebarIcon(SidebarIcon which, const QColor& colour, int size = 19);

// ---------------------------------------------------------------------------------------------
// Transport icons
// ---------------------------------------------------------------------------------------------
//
// ORIGINAL GLYPHS, requested by the user: "Can we use icons similar to Cakewalk Sonar (don't copy, make
// originals) instead of labels in buttons?" They are drawn here for the same three reasons the rail's are —
// the theme's colours, no asset pipeline, and no binary blob in the repository.
//
// WHAT MAKES THEM OURS. Three deliberate departures from the transport glyphs every DAW shares, so this is
// "similar in role" rather than a copy:
//   * **Rewind has three chevrons, not two**, and they are rounded rather than sharp.
//   * **Stop is a rounded SQUARE, not a circle** — a circle reads as record, which is the one thing a stop
//     button must not look like.
//   * **Pause is a single wide bar with a notch cut from each side**, instead of two separate bars.
// The shapes a user must recognise instantly (a triangle plays, a square stops) are kept, because a
// transport whose glyphs have to be learned is worse than one with words.
enum class TransportIcon {
  RewindToStart,  // a bar with a chevron against it
  Play,           // a right triangle
  Pause,          // one wide bar, notched on both sides
  Stop,           // a rounded square
  Loop,           // a closed arrow circuit
  Snap,           // a ruler tick with a magnet bar
  Reverb,         // reflection / echo waves
  // THE METRONOME (the user, 2026-10-24, supplied a metronome SVG and asked for this button). Drawn in the same painted
  // vocabulary as every other glyph here: a tapering body, a base, the pendulum arm and its scale ticks.
  Metronome,
};

// `on` lets a stateful glyph (Loop, Snap) read as engaged without a second icon; it is ignored by the
// others, so a caller can pass it unconditionally.
[[nodiscard]] QIcon transportIcon(TransportIcon which, const QColor& colour, int size = 18,
                                  bool on = true);

// The File pane's four operations. Drawn for the same three reasons as every other glyph here, and they exist
// because the first version of that pane used plain text buttons while the transport beside it used painted
// icons — two control vocabularies in one banner.
//
// THE GLYPHS CARRY A FOLDED CORNER, which is what makes them a family rather than four unrelated pictures: New
// is a blank page, Open is a page with an arrow entering it, Save is a page with a bar laid across its foot, and
// Export is the same page with an arrow leaving. The fold is the constant.
//
// TEXT STAYS BESIDE THEM. New/Open/Save are among the most ambiguous icons in software — three pages that differ
// by a small mark — so the label is what disambiguates, and the glyph gives the button the same visual weight as
// the transport's. Icon alone would be prettier and less clear.
enum class FileIcon {
  New,     // a blank page with a folded corner
  Open,    // a page with an arrow entering from the left
  Save,    // a page with a bar across its foot
  Export,  // a page with an arrow leaving to the right
};

[[nodiscard]] QIcon fileIcon(FileIcon which, const QColor& colour, int size = 16);

// Opcodes / chip icon: a square IC package with pin lines extending from all four edges.
[[nodiscard]] QIcon chipIcon(const QColor& colour, int size = 12);

}  // namespace akseq::ui
