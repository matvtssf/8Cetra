#pragma once

// THE SNAP GRID — one model for the snap pane, the piano roll's edits, the sequencer's note edges and the
// snapped guide line every pane draws (the user, 2026-10-24: "We also need a dropdown for the snap levels…
// and when snap is enabled in the sequence view, all panes (sequencer/piano roll/effects) will have a snapped
// vertical line appear where the mouse is is closest to it").
//
// WHY THIS IS A HEADER AND NOT A CLASS IN shell.cpp: four different widgets have to agree on what a snap step
// IS — the pane that offers the choice, and the three panes that draw with it. Putting the arithmetic in one
// place is what stops the guide line and the edit that follows it from disagreeing by a tick.
//
// THE UNITS ARE THE USER'S OWN LIST, in their order:
//   Smart (dynamic based on your zoom level), Whole, Half, Quarter, Eighth, Sixteenth, Thirtysecondth,
//   Sixtyfourth, Measure, Ticks, Seconds
// with the two modifiers they asked for beside the dropdown: a triplet toggle ("3") and a dotted toggle (".").

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace akseq::ui {

enum class SnapUnit {
  Smart,        // the finest grid whose lines are at least kSmartMinPixels apart at this pane's zoom
  Whole,
  Half,
  Quarter,
  Eighth,
  Sixteenth,
  ThirtySecond,
  SixtyFourth,
  Measure,      // a COUNT of measures, typed by the user
  Ticks,        // a COUNT of ticks, typed by the user
  Seconds,      // a COUNT of seconds, typed by the user (resolved through the tempo)
};

inline constexpr int kSnapUnitCount = 11;

// SNAP TO / SNAP BY (the user, 2026-10-24, in their own words):
//
//   "Snap To - What it does: Aligns the starting point or boundary of your data directly to the nearest grid line
//    or selected landmark. Best used for: Snapping the front edge of a clip, a MIDI note, or an automation node
//    right onto a specific beat, measure, or marker."
//
//   "Snap By - What it does: Moves your data by the amount of the grid resolution, keeping its current relative
//    offset intact. Best used for: Shifting a note or clip forward or backward by a fixed musical interval (like an
//    eighth note or a quarter note) rather than forcing it to lock onto an exact grid line."
//
// They are two ways to apply the SAME step, which is why they live in this model: `To` rounds an absolute position,
// `By` rounds the DISTANCE the gesture asked for. A grid that got this wrong in one pane and right in another would
// be the same class of bug the guide line had.
enum class SnapWhen {
  To,  // round the position to the nearest line
  By,  // round the movement to a whole number of steps, keeping the offset
};

inline constexpr int kSnapWhenCount = 2;

// The finest on-screen spacing a grid line may have before "Smart" steps up to the next coarser level. Ten
// pixels is about one note head: below that the lines are a picket fence rather than a guide.
inline constexpr double kSmartMinPixels = 10.0;

struct SnapGrid {
  bool enabled = false;
  SnapUnit unit = SnapUnit::Smart;
  // The typed quantity for Measure / Ticks / Seconds. Ignored by the note-value units, which are fixed by
  // their names.
  int quantity = 1;
  bool triplet = false;  // x 2/3
  bool dotted = false;   // x 3/2
  SnapWhen when = SnapWhen::To;
  bool operator==(const SnapGrid&) const = default;

  // THE MODIFIER. Both together cancel out to 1 (2/3 * 3/2), which is the only honest reading of a grid that is
  // asked to be dotted AND triplet at once; the pane lets the user press both, so the arithmetic has to say
  // what that means rather than silently preferring one.
  [[nodiscard]] double modifier() const {
    double m = 1.0;
    if (triplet) m *= 2.0 / 3.0;
    if (dotted) m *= 3.0 / 2.0;
    return m;
  }

  [[nodiscard]] bool customQuantity() const {
    return unit == SnapUnit::Measure || unit == SnapUnit::Ticks || unit == SnapUnit::Seconds;
  }

  // THE STEP IN TICKS for this song. `ticksPerBeat` is the sequence's own 0xFD-derived ppqn (ticks per QUARTER
  // note), `beatsPerMeasure` its numerator, `bpm` the tempo Seconds has to resolve through, and `pixelsPerTick`
  // the calling pane's zoom, which only Smart reads (0 when the caller has no zoom to report).
  [[nodiscard]] int stepTicks(int ticksPerBeat, int beatsPerMeasure, double bpm,
                              double pixelsPerTick = 0.0) const {
    const int tpb = std::max(1, ticksPerBeat);
    const int beats = std::max(1, beatsPerMeasure);
    const int measureTicks = tpb * beats;
    const int quantityClamped = std::clamp(quantity, 1, 9999);

    int base = 0;
    switch (unit) {
      case SnapUnit::Whole: base = tpb * 4; break;
      case SnapUnit::Half: base = tpb * 2; break;
      case SnapUnit::Quarter: base = tpb; break;
      case SnapUnit::Eighth: base = tpb / 2; break;
      case SnapUnit::Sixteenth: base = tpb / 4; break;
      case SnapUnit::ThirtySecond: base = tpb / 8; break;
      case SnapUnit::SixtyFourth: base = tpb / 16; break;
      case SnapUnit::Measure: base = measureTicks * quantityClamped; break;
      case SnapUnit::Ticks: base = quantityClamped; break;
      case SnapUnit::Seconds: {
        // SECONDS ARE TICKS THROUGH THE TEMPO, and through the song's own ppqn: a quarter note is `tpb` ticks and
        // lasts 60/bpm seconds, so one tick is 60/(bpm*tpb) seconds.
        const double safeBpm = bpm > 0.0 ? bpm : 120.0;
        const double ticks = static_cast<double>(quantityClamped) * safeBpm * static_cast<double>(tpb) / 60.0;
        base = static_cast<int>(std::llround(ticks));
        break;
      }
      case SnapUnit::Smart: {
        // THE ZOOM-DRIVEN LADDER. Walk from the finest value a tracker would use up to a whole measure and take
        // the first one whose lines are far enough apart; a pane that reports no zoom gets sixteenths, which is
        // the finest level the user's list names for hand editing.
        const int ladder[] = {std::max(1, tpb / 16), std::max(1, tpb / 8), std::max(1, tpb / 4),
                              std::max(1, tpb / 2), tpb, tpb * 2, tpb * 4, measureTicks};
        base = measureTicks;
        if (pixelsPerTick > 0.0) {
          for (const int candidate : ladder) {
            if (static_cast<double>(candidate) * pixelsPerTick >= kSmartMinPixels) {
              base = candidate;
              break;
            }
          }
        } else {
          base = std::max(1, tpb / 4);
        }
        break;
      }
    }

    if (base < 1) base = 1;
    // A modifier on a note value has to survive rounding at the coarse end: 3/2 of a measure is 1.5 measures,
    // and the shortest legal step is still one tick.
    const double modified = static_cast<double>(base) * modifier();
    const int step = static_cast<int>(std::llround(modified));
    return std::max(1, step);
  }

  // SNAP BY: a DISTANCE rounded to a whole number of steps. The offset is what survives — a note 5 ticks after the
  // beat stays 5 ticks after it when the gesture asks for one step, which is exactly what "keeping its current
  // relative offset intact" means. Rounds to the nearest step so a drag back to where it started lands back where it
  // started rather than one step on.
  [[nodiscard]] int snapDelta(int delta, int ticksPerBeat, int beatsPerMeasure, double bpm,
                              double pixelsPerTick = 0.0) const {
    if (!enabled) return delta;
    const int step = stepTicks(ticksPerBeat, beatsPerMeasure, bpm, pixelsPerTick);
    if (step <= 1) return delta;
    const int half = step / 2;
    const int biased = delta >= 0 ? delta + half : delta - half;
    return (biased / step) * step;
  }

  // THE NEAREST SNAPPED TICK to `raw`. Rounds to the closest grid line rather than down, because the guide
  // line's whole job is to show where the edit will land — and the edit lands on the nearest line.
  [[nodiscard]] std::int32_t snapTick(std::int32_t raw, int ticksPerBeat, int beatsPerMeasure, double bpm,
                                      double pixelsPerTick = 0.0) const {
    if (!enabled) return raw;
    const int step = stepTicks(ticksPerBeat, beatsPerMeasure, bpm, pixelsPerTick);
    if (step <= 1) return raw;
    const std::int32_t t = std::max<std::int32_t>(0, raw);
    const std::int32_t half = step / 2;
    return ((t + half) / step) * step;
  }
};

}  // namespace akseq::ui
