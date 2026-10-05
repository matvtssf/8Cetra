#include "akseq/view/song_layout.h"

#include <algorithm>
#include <cmath>

namespace akseq::view {
namespace {

using codec::akao::Category;
using codec::akao::Event;

// The meter is declared by the sequence as (ticksPerBeat, beatsPerMeasure); the denominator is the
// reference implementation's `(ppqn * 4) / ticksPerBeat`. Read from the events rather than stored,
// because surfacing a meter list on the model is U5's job and the ruler only needs the bar length.
struct Meter {
  int ticksPerBeat = 0;
  int beatsPerMeasure = 0;
};

Meter firstMeter(const Sequence& seq) {
  for (const auto& track : seq.tracks) {
    for (const Event& e : track.events) {
      if (e.opcode == 0xFD) {
        const int ticksPerBeat = static_cast<int>(e.raw[0]);
        const int beats = static_cast<int>(e.raw[1]);
        if (ticksPerBeat != 0 && beats != 0) return Meter{ticksPerBeat, beats};
      }
    }
  }
  return Meter{};
}

}  // namespace

SongLayout buildSongLayout(const Sequence& seq, const SongLayoutOptions& options) {
  SongLayout layout;
  layout.labelWidth = options.labelWidth;
  layout.rowHeight = options.rowHeight;
  layout.rulerHeight = options.rulerHeight;
  layout.blockWidth = options.blockWidth;
  layout.lastTick = 0;

  const int blockLeft = options.labelWidth + options.blockInset;

  // --- one row per track ---------------------------------------------------------------
  int y = options.rulerHeight;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const auto& track = seq.tracks[t];

    TrackRow row;
    row.y = y;
    row.height = options.rowHeight;
    row.track = t;
    row.label = std::to_string(t + 1);  // the channel number, 1-based as a musician counts

    int lowest = 1 << 30;
    int highest = -(1 << 30);
    for (const Event& e : track.events) {
      if (e.category != Category::Note || e.key < 0) continue;
      lowest = std::min(lowest, e.key);
      highest = std::max(highest, e.key);
    }
    if (lowest > highest) {
      lowest = 60;
      highest = 60;
    }

    RegionBlock& block = row.block;
    block.x = blockLeft;
    block.y = row.y + 2;
    block.width = options.blockWidth;
    block.height = std::max(options.rowHeight - 5, 3);
    block.track = t;
    block.lowestKey = lowest;
    block.highestKey = highest;

    for (const Event& e : track.events) {
      if (e.category != Category::Note || e.key < 0) continue;
      ++block.noteCount;
    }
    layout.rows.push_back(std::move(row));
    y += options.rowHeight + options.rowGap;
  }
  layout.height = y;

  // --- the song's tick span, for scaling every block -----------------------------------
  std::uint32_t lastTick = 0;
  for (const auto& track : seq.tracks) {
    for (const Event& e : track.events) {
      lastTick = std::max<std::uint32_t>(
          lastTick, static_cast<std::uint32_t>(std::max(e.tick, 0) + std::max(e.duration, 1)));
    }
  }
  if (lastTick == 0) lastTick = 1;
  layout.lastTick = lastTick;
  layout.width = blockLeft + options.blockWidth;

  const double xPerTick = static_cast<double>(options.blockWidth) / static_cast<double>(lastTick);

  // --- the blips, now that the scale is known ------------------------------------------
  for (auto& row : layout.rows) {
    const auto& track = seq.tracks[row.track];
    const int span = std::max(row.block.highestKey - row.block.lowestKey, 1);
    const float blockH = static_cast<float>(row.block.height);
    for (const Event& e : track.events) {
      if (e.category != Category::Note || e.key < 0) continue;
      const double left = static_cast<double>(std::max(e.tick, 0)) * xPerTick;
      double right = static_cast<double>(std::max(e.tick, 0) + std::max(e.duration, 1)) * xPerTick;
      // A one-tick note must still be visible: a summary that rounds notes away is a summary that
      // lies about which parts of the song are dense.
      if (right - left < 1.0) right = left + 1.0;

      const double normalised = static_cast<double>(e.key - row.block.lowestKey) / span;
      const float bottom = blockH * static_cast<float>(1.0 - normalised);
      const float top = std::max(bottom - 1.5f, 0.0f);

      RegionBlip blip;
      blip.left = static_cast<float>(left);
      blip.right = static_cast<float>(right);
      blip.top = top;
      blip.bottom = std::min(bottom, blockH);
      row.block.blips.push_back(blip);
    }
  }

  // --- the measure ruler ----------------------------------------------------------------
  //
  // From the sequence's own 0xFE Measure markers, which carry absolute bar numbers: the data
  // declares its bar numbers, so the ruler should read them rather than count bars and hope. When a
  // song has none, synthesise marks from the declared meter so the pane is never ruler-less.
  bool anyDeclared = false;
  for (const auto& track : seq.tracks) {
    for (const Event& e : track.events) {
      if (e.opcode != 0xFE) continue;
      MeasureMark mark;
      mark.tick = e.tick;
      mark.number = static_cast<int>(e.raw[0] | (e.raw[1] << 8));
      mark.x = static_cast<int>(static_cast<double>(mark.tick) * xPerTick);
      mark.labelled = true;
      layout.measures.push_back(mark);
      anyDeclared = true;
    }
  }
  // One marker can appear on several tracks at the same tick; collapse duplicates so the ruler is
  // not drawn three times over.
  if (anyDeclared) {
    std::sort(layout.measures.begin(), layout.measures.end(),
              [](const MeasureMark& a, const MeasureMark& b) { return a.tick < b.tick; });
    std::vector<MeasureMark> unique;
    for (const auto& mark : layout.measures) {
      if (!unique.empty() && unique.back().tick == mark.tick) continue;
      unique.push_back(mark);
    }
    layout.measures = std::move(unique);
  }

  const Meter meter = firstMeter(seq);
  if (meter.ticksPerBeat != 0) {
    layout.firstTicksPerBeat = meter.ticksPerBeat;
    layout.firstBeatsPerMeasure = meter.beatsPerMeasure;
  }
  if (layout.measures.empty()) {
    const int ticksPerBar =
        meter.ticksPerBeat != 0 ? meter.ticksPerBeat * meter.beatsPerMeasure : seq.ppqn * 4;
    if (ticksPerBar > 0) {
      int number = 1;
      for (std::int64_t tick = 0; tick <= static_cast<std::int64_t>(lastTick);
           tick += ticksPerBar, ++number) {
        MeasureMark mark;
        mark.tick = static_cast<int>(tick);
        mark.number = number;
        mark.x = static_cast<int>(static_cast<double>(tick) * xPerTick);
        mark.labelled = false;
        layout.measures.push_back(mark);
        if (layout.measures.size() > 4096) break;  // a guard, not a limit anyone should reach
      }
    }
  }

  for (const auto& track : seq.tracks) {
    for (const Event& e : track.events) {
      if (e.opcode == 0xE8) ++layout.tempoEvents;
      if (e.opcode == 0xFD) ++layout.meterEvents;
    }
  }
  return layout;
}

int trackRowAt(const SongLayout& layout, int y) {
  for (std::size_t i = 0; i < layout.rows.size(); ++i) {
    const auto& row = layout.rows[i];
    if (y >= row.y && y < row.y + row.height) return static_cast<int>(i);
  }
  return -1;
}

}  // namespace akseq::view
