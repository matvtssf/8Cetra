// Akao Sequencer — arrangement layout checks (docs/09, milestone U1).
//
// Fixture-free: the layout is pure geometry over a `Sequence`, so it should be provable without a
// song file and on any machine. The point of asserting here rather than looking at a window is that
// the classic failure of this kind of view — a click that lands on a different row than the one
// drawn under it, or a block that draws outside its own rectangle — is a geometry bug, not a
// drawing bug, and geometry can be checked exactly.

#include "akseq/view/song_layout.h"

#include <cstdio>
#include <string>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::view::SongLayoutOptions;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// A synthetic song with a known shape: three tracks, distinct key ranges, a declared meter, measure
// markers and a tempo. Everything below is asserted against numbers this function puts there, so a
// failure names the invariant rather than a mood.
Sequence makeSong() {
  Sequence seq;
  seq.length = 4096;
  seq.offset = 0;
  seq.vma = 0x801D0000;
  seq.ppqn = 48;

  // Track 0: a rising scale over 96 ticks, keys 60..71.
  Track a;
  a.offset = 0x0040;
  for (int i = 0; i < 12; ++i) {
    Event e;
    e.offset = static_cast<std::uint32_t>(0x0040 + i);
    e.opcode = static_cast<std::uint8_t>(i * 11);
    e.category = Category::Note;
    e.tick = i * 8;
    e.duration = 8;
    e.key = 60 + i;
    a.events.push_back(e);
  }
  // A declared 4/4 meter and two measure markers, on the track musicians would put them on.
  Event meter;
  meter.offset = 0x0050;
  meter.opcode = 0xFD;
  meter.category = Category::Meter;
  meter.operandBytes = 2;
  meter.raw[0] = 48;  // ticksPerBeat
  meter.raw[1] = 4;   // beatsPerMeasure -> denominator (48*4)/48 = 4, so 4/4
  a.events.push_back(meter);
  for (int m = 0; m < 3; ++m) {
    Event mark;
    mark.offset = static_cast<std::uint32_t>(0x0060 + m * 2);
    mark.opcode = 0xFE;
    mark.category = Category::Meter;
    mark.operandBytes = 2;
    mark.tick = m * 192;
    mark.raw[0] = static_cast<std::uint8_t>(m + 1);
    mark.raw[1] = 0;
    a.events.push_back(mark);
  }
  Event tempo;
  tempo.offset = 0x0070;
  tempo.opcode = 0xE8;
  tempo.category = Category::Control;
  tempo.operandBytes = 2;
  tempo.raw[0] = 0x70;
  tempo.raw[1] = 0x44;
  a.events.push_back(tempo);
  seq.tracks.push_back(std::move(a));

  // Track 1: a low bass line, keys 36..43.
  Track b;
  b.offset = 0x0100;
  for (int i = 0; i < 8; ++i) {
    Event e;
    e.offset = static_cast<std::uint32_t>(0x0100 + i);
    e.opcode = static_cast<std::uint8_t>(i * 11);
    e.category = Category::Note;
    e.tick = i * 24;
    e.duration = 20;
    e.key = 36 + i;
    b.events.push_back(e);
  }
  seq.tracks.push_back(std::move(b));

  // Track 2: deliberately silent. A silent channel is a real part of the arrangement, and the layout
  // must still give it a row or the channel numbering would lie.
  Track c;
  c.offset = 0x0200;
  seq.tracks.push_back(std::move(c));
  return seq;
}

}  // namespace

int main() {
  std::printf("song_layout: arrangement geometry for the two-pane editor\n");
  const Sequence song = makeSong();
  const auto layout = akseq::view::buildSongLayout(song);

  // --- one row per track, in order ------------------------------------------------------
  {
    std::printf("[1] one row per channel, in track order\n");
    check(layout.rows.size() == song.tracks.size(), "a row per track, including the silent one");
    for (std::size_t i = 0; i < layout.rows.size(); ++i) {
      check(layout.rows[i].track == i, "row " + std::to_string(i) + " maps to track " +
                                           std::to_string(i));
      check(layout.rows[i].label == std::to_string(i + 1),
            "row " + std::to_string(i) + " is labelled with its channel number");
    }
  }

  // --- rows tile the pane without overlapping -------------------------------------------
  {
    std::printf("[2] rows tile the pane: ordered, non-overlapping, inside the layout\n");
    int previousBottom = 0;
    for (const auto& row : layout.rows) {
      check(row.height > 0, "row has a positive height");
      check(row.y >= previousBottom, "row starts at or after the previous row's end");
      check(row.y + row.height <= layout.height, "row lies inside the layout height");
      previousBottom = row.y + row.height;
    }
  }

  // --- every block lies inside its own row, and inside the pane -------------------------
  {
    std::printf("[3] every region block is inside its row and inside the pane\n");
    for (const auto& row : layout.rows) {
      const auto& b = row.block;
      check(b.x >= layout.labelWidth, "block starts after the channel-number column");
      check(b.x + b.width <= layout.width, "block ends inside the layout width");
      check(b.y >= row.y && b.y + b.height <= row.y + row.height,
            "block is vertically inside its own row");
      check(b.height > 0 && b.width > 0, "block has a positive size");
    }
  }

  // --- blips are inside their block, and ordered by time -------------------------------
  {
    std::printf("[4] blips lie inside their block and run left to right\n");
    std::size_t total = 0;
    for (const auto& row : layout.rows) {
      const auto& b = row.block;
      check(b.blips.size() == b.noteCount,
            "the block has one blip per note (track " + std::to_string(row.track) + ")");
      float previousLeft = -1.0f;
      for (const auto& blip : b.blips) {
        ++total;
        check(blip.left >= 0.0f, "blip starts inside the block horizontally");
        check(blip.left <= b.width && blip.right <= b.width + 0.5f,
              "blip ends inside the block width");
        check(blip.right > blip.left, "a blip is never zero-width, so a dense passage cannot vanish");
        check(blip.top >= 0.0f && blip.bottom <= static_cast<float>(b.height) + 0.5f,
              "blip is inside the block height");
        check(blip.top <= blip.bottom, "blip top is above its bottom");
        check(blip.left >= previousLeft, "blips are in time order");
        previousLeft = blip.left;
      }
    }
    check(total == 20, "20 notes across the synthetic song produced 20 blips");
    check(layout.rows[2].block.blips.empty(), "the silent track has no blips");
  }

  // --- the ruler comes from the sequence's own measure markers --------------------------
  {
    std::printf("[5] the ruler reads the declared measures rather than counting bars\n");
    check(layout.measures.size() == 3, "three declared measure markers were found");
    check(!layout.measures.empty() && layout.measures[0].tick == 0, "the first measure is at tick 0");
    check(layout.measures[0].number == 1, "the first measure is numbered 1");
    check(layout.measures[0].labelled, "declared measures are labelled; synthesised ones are not");
    for (std::size_t i = 1; i < layout.measures.size(); ++i) {
      check(layout.measures[i].tick > layout.measures[i - 1].tick, "measure ticks increase");
      check(layout.measures[i].x > layout.measures[i - 1].x, "measure x increases with tick");
    }
    check(layout.measures.back().x <= layout.width, "every measure mark is inside the pane");
  }

  // --- the meter and tempo are reported, not silently dropped --------------------------
  {
    std::printf("[6] the meter and tempo the sequence declares are reported\n");
    check(layout.firstTicksPerBeat == 48, "ticksPerBeat was read from the 0xFD event");
    check(layout.firstBeatsPerMeasure == 4, "beatsPerMeasure was read from the 0xFD event");
    check(layout.meterEvents == 1, "one meter event counted");
    check(layout.tempoEvents == 1, "one tempo event counted");
  }

  // --- hit-testing agrees with the rectangles ------------------------------------------
  {
    std::printf("[7] hit-testing agrees with what was laid out\n");
    for (std::size_t i = 0; i < layout.rows.size(); ++i) {
      const auto& row = layout.rows[i];
      check(akseq::view::trackRowAt(layout, row.y) == static_cast<int>(i),
            "the row's top edge hits row " + std::to_string(i));
      check(akseq::view::trackRowAt(layout, row.y + row.height - 1) == static_cast<int>(i),
            "the row's last pixel hits row " + std::to_string(i));
      check(akseq::view::trackRowAt(layout, row.y + row.height) != static_cast<int>(i),
            "the pixel just below the row does not hit it");
    }
    check(akseq::view::trackRowAt(layout, -1) == -1, "above the pane hits nothing");
    check(akseq::view::trackRowAt(layout, layout.height + 100) == -1, "below the pane hits nothing");
    // The gap between rows must hit nothing rather than the row above it, or a click on the gap
    // selects the wrong channel.
    if (layout.rows.size() >= 2) {
      const int gap = layout.rows[0].y + layout.rows[0].height;
      if (gap < layout.rows[1].y) {
        check(akseq::view::trackRowAt(layout, gap) == -1, "the gap between rows hits no row");
      }
    }
  }

  // --- a song with no meter and no markers still gets a usable ruler -------------------
  {
    std::printf("[8] a song that declares nothing still gets a ruler\n");
    Sequence bare;
    bare.ppqn = 48;
    Track t;
    Event e;
    e.category = Category::Note;
    e.key = 60;
    e.tick = 0;
    e.duration = 1000;
    t.events.push_back(e);
    bare.tracks.push_back(t);
    const auto bareLayout = akseq::view::buildSongLayout(bare);
    check(!bareLayout.measures.empty(), "a ruler was synthesised");
    check(!bareLayout.measures[0].labelled, "synthesised marks are marked as not declared");
    check(bareLayout.firstTicksPerBeat == 0, "no meter was invented");
    check(bareLayout.lastTick >= 1000, "the song span came from the events");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
