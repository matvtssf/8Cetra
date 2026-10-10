// Akao Sequencer — piano-roll layout and rendering.
//
// The layout is computed once, in portable code, and consumed by two very different front ends:
// an SVG serializer (for a quick look, and for anything without a window) and the Win32 app, which
// draws it with GDI. Geometry lives here so the two cannot drift apart.
//
// Why a native window rather than a toolkit: the dossier's Flutter-vs-JUCE question (OQ-1) still
// needs the Japanese IME test to settle, and that test should decide the *editing* UI. A window
// that opens a song and shows the music should not wait on it. The UI here is a thin shell over
// `akseq_core`, which stays portable, so replacing the shell later is a contained job.

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::view {

// A REAL PIANO'S RANGE: A0 (21) to C8 (108), 88 keys — the same range the on-screen keyboard draws
// (`ui/keyboard_pane.h`'s `kFirstKey`/`kKeyCount` name the identical pair). Named here because the notation
// can be asked for the whole keyboard rather than for the span its notes happen to use.
inline constexpr int kPianoFirstKey = 21;
inline constexpr int kPianoLastKey = 108;

struct PianoRollOptions {
  std::string title;            // drawn in the header; pass the song name
  double targetWidth = 2400.0;  // width of the roll area, in pixels
  // PIXELS PER TICK, when the caller has an axis of its own to obey.
  //
  // Zero means "fit the sequence to `targetWidth`", which is what every standalone caller wants and what
  // the PNG/SVG export still does. A non-zero value OVERRIDES `targetWidth` and makes the layout use that
  // scale exactly, with `rollWidth = lastTick * pixelsPerTick`.
  //
  // This exists because deriving the scale from a width makes the roll's zoom a function of the pane it is
  // drawn in, which is wrong for a view that shares a timeline with other panes: the shell's arrangement,
  // notation and effect rack all draw on ONE axis, and a successor that re-derived its own scale from its
  // own width disagreed with it (measured 0.060013 against the axis's 0.050000) no matter what width was
  // passed, because `lastTick` is the sequence's span and not the axis's — the axis counts unrolled loops
  // and the layout does not.
  double pixelsPerTick = 0.0;
  double minRowHeight = 3.0;
  double maxRowHeight = 14.0;
  double targetHeight = 900.0;  // height of the roll area, in pixels
  bool showTrackLabels = true;
  bool showGrid = true;         // bar lines and octave rows
  // WHICH TRACK THE ROLL IS FOR, or -1 for all of them.
  //
  // The pane draws ONE track - the user selects it in the arrangement - but the layout was computed over every
  // track and the FILTER was applied only at paint time. So `keyLow`/`keyHigh` came from all sixteen tracks and
  // the rows were squeezed to fit a range the pane never shows: measured `keyLow=19 keyHigh=81 rowHeight=5` for
  // a track whose notes span 49..56, which should be ~30px rows. That is the "the preview looks wrong" defect:
  // the notes were drawn in the right place at a fifth of the size they deserved.
  //
  // Filtering here rather than at paint time also means the note count, the row count and the hit rectangles all
  // describe the same set the painter draws.
  int track = -1;
  // A FIXED PITCH RANGE, when the caller wants the whole keyboard rather than the span of the notes.
  //
  // -1 (the default) keeps the derived range, which is what the standalone SVG/PNG export wants: a picture of
  // the music should show the music's own span rather than eighty-eight rows of mostly empty keyboard.
  //
  // The notation pane states `kPianoFirstKey`..`kPianoLastKey` instead, because a keyboard that changes
  // length when the user selects another track is not a keyboard: a pitch has to stay at one place on the
  // screen. An explicit range is used EXACTLY — no semitone of margin at each end — so the top and bottom
  // keys land on the rows a piano's own keys would.
  int keyLowOverride = -1;
  int keyHighOverride = -1;
};

struct NoteRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  int key = 0;
  std::uint32_t tick = 0;
  std::size_t track = 0;
  // Index of the source event within `Track::events`. Carried so a front end can turn a click back
  // into a model change — an editor needs the identity of the note, not just where it is drawn.
  std::size_t eventIndex = 0;
};

struct PitchRow {
  int y = 0;
  int key = 0;
  bool isOctave = false;  // a C — drawn brighter and labelled
};

struct GridLine {
  int x = 0;
  std::uint32_t tick = 0;
};

struct TrackLegendEntry {
  std::size_t track = 0;
  std::size_t noteCount = 0;
  int x = 0;
  int y = 0;
};

struct PianoRollLayout {
  int width = 0;
  int height = 0;
  int marginLeft = 0;
  int marginTop = 0;
  int rollWidth = 0;
  int rollHeight = 0;
  int rowHeight = 0;
  int keyLow = 0;
  int keyHigh = 0;
  std::uint32_t lastTick = 0;
  std::size_t noteCount = 0;
  std::size_t trackCount = 0;
  std::vector<NoteRect> notes;
  std::vector<PitchRow> rows;
  std::vector<GridLine> grid;
  std::vector<TrackLegendEntry> legend;
};

// Portable geometry for a decoded sequence. No drawing, no platform, no allocation beyond the
// returned vectors.
[[nodiscard]] PianoRollLayout buildPianoRollLayout(const codec::akao::Sequence& seq,
                                                   const PianoRollOptions& options);

// A stable colour per track index, so an instrument stays identifiable across the roll.
[[nodiscard]] const char* trackColour(std::size_t track) noexcept;

// Serialize the layout as a standalone SVG document.
//
// PROVENANCE / D9: the SVG is a rendering of the music. It encodes note positions and must never be
// committed, exactly like the full event transcription. Write it to an ignored path (`out/`,
// `build-*/`) or a scratch directory.
[[nodiscard]] std::string renderPianoRollSvg(const codec::akao::Sequence& seq,
                                             const PianoRollOptions& options);

}  // namespace akseq::view
