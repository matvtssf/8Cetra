// Akao Sequencer — piano-roll rendering (SVG).
//
// The first thing in this project a human can look at. It renders a decoded AKAO sequence as a
// piano roll: x is time in ticks, y is pitch, one rectangle per note, coloured per track.
//
// Why SVG and not a window: it needs no toolkit decision, no windowing dependency and no
// platform code, and it turns the decoded model into something visible immediately. The dossier's
// UI-toolkit question (OQ-1, Flutter vs JUCE) is still open and still needs the Japanese IME test
// to settle it; this deliberately does not pre-empt that. A native window is M8 proper.
//
// PROVENANCE / D9: the SVG is a rendering of the music. It encodes note positions and therefore
// must never be committed, exactly like the full event transcription. Write it to an ignored path
// (`out/`, `build-*/`) or a scratch directory. Only code, and digests over content, are committed.

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstddef>
#include <string>

namespace akseq::view {

struct PianoRollOptions {
  std::string title;            // drawn in the header; pass the song name
  double targetWidth = 2400.0;  // width of the roll area in SVG units
  double minRowHeight = 3.0;
  double maxRowHeight = 14.0;
  double targetHeight = 900.0;  // height of the roll area in SVG units
  bool showTrackLabels = true;
  bool showGrid = true;         // octave lines and a beat grid
};

// Render `seq` as a standalone SVG document.
//
// Tracks are coloured by index so an instrument can be followed across the roll. Notes are drawn
// from `Event::tick` with `Event::duration`, so a note that is decoded but has no duration (a
// malformed model) still appears as a minimum-width marker rather than vanishing silently.
[[nodiscard]] std::string renderPianoRollSvg(const codec::akao::Sequence& seq,
                                             const PianoRollOptions& options);

}  // namespace akseq::view
