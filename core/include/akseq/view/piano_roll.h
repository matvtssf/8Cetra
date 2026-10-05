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

struct PianoRollOptions {
  std::string title;            // drawn in the header; pass the song name
  double targetWidth = 2400.0;  // width of the roll area, in pixels
  double minRowHeight = 3.0;
  double maxRowHeight = 14.0;
  double targetHeight = 900.0;  // height of the roll area, in pixels
  bool showTrackLabels = true;
  bool showGrid = true;         // bar lines and octave rows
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
