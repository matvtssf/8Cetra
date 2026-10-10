// Akao Sequencer — the arrangement layout for the two-pane editor (docs/09, milestones U1-U2).
//
// Portable geometry: tracks x ticks for the upper pane, and a measure ruler for its header. No
// window handle, no device context, no drawing — the same discipline `piano_roll.h` follows, and for
// the same reason: a click that lands on a different row than the one drawn under it is the classic
// failure of this kind of view, and it is catchable as an assertion rather than as a screenshot.
//
// What this is FOR: the upper pane shows one row per channel with a zoomed-out "region block" — a
// scaled-down summary of the whole track — and a measure ruler above it. The lower pane draws the
// selected region in notation. This file computes the upper pane.

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::view {

using codec::akao::Sequence;

// One note, reduced to the block's own coordinate space so drawing is a rectangle fill and nothing
// else. Positions are in BLOCK pixels, already scaled: the block is the whole song squeezed into a
// fixed width, so a one-tick note is still at least a pixel wide.
struct RegionBlip {
  float left = 0.0f;
  float right = 0.0f;
  float top = 0.0f;
  float bottom = 0.0f;
};

struct RegionBlock {
  int x = 0;  // absolute, within the layout's coordinate space
  int y = 0;
  int width = 0;
  int height = 0;
  std::size_t track = 0;
  std::size_t noteCount = 0;
  int lowestKey = 0;
  int highestKey = 0;
  std::vector<RegionBlip> blips;
};

struct TrackRow {
  int y = 0;
  int height = 0;
  std::size_t track = 0;
  std::string label;  // the channel number, as the specification asks
  RegionBlock block;
};

struct MeasureMark {
  int x = 0;
  int tick = 0;
  int number = 0;
  bool labelled = true;  // false when the ruler is synthesising marks rather than reading them
};

struct SongLayoutOptions {
  int labelWidth = 92;   // width of the channel-number column
  int rowHeight = 34;    // one channel per row
  int rowGap = 2;
  int rulerHeight = 22;
  int blockWidth = 1180;  // the whole song, squeezed into this many pixels
  int blockInset = 6;     // padding between the label column and the block
  // Diagnostic: how the ruler was built, for the geometry report.
  std::string rulerNote;
};

struct SongLayout {
  int width = 0;
  int height = 0;
  int rulerHeight = 0;
  int labelWidth = 0;
  int rowHeight = 0;
  int blockWidth = 0;
  std::uint32_t lastTick = 0;
  std::vector<TrackRow> rows;
  std::vector<MeasureMark> measures;
  int tempoEvents = 0;      // for the transport readout, so the caller does not re-scan
  int meterEvents = 0;
  int firstTicksPerBeat = 0;   // 0 when the sequence declares no meter
  int firstBeatsPerMeasure = 0;
};

// Build the arrangement layout. Row order follows `Sequence::tracks`; a track with no notes still
// gets a row, because a silent channel is a real part of the arrangement and hiding it would make the
// channel numbering lie.
[[nodiscard]] SongLayout buildSongLayout(const Sequence& seq, const SongLayoutOptions& options = {});

// Which row contains this y, or -1. Exists as its own function so hit-testing and drawing cannot
// drift apart: the app calls this rather than re-deriving the arithmetic from the rectangles.
[[nodiscard]] int trackRowAt(const SongLayout& layout, int y);

}  // namespace akseq::view
