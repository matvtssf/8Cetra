// Akao Sequencer — the driver's LFO waveform tables.
//
// The shapes behind the third operand of 0xB4 (vibrato) and 0xB8 (tremolo). Until this table existed
// every shape rendered as a sine, because the operand was misread as a depth - docs/10 §10.4.
//
// Fixture-free, and the checks are chosen so they would FAIL if the table were transcribed wrongly or
// the loop rule misapplied. The interesting one is the ramp: several forms are not one cycle but four
// sub-cycles of increasing amplitude, and the whole reason for carrying these tables is that a sine
// has no ramp. A test that only checked "the table is non-empty" would pass on a wrong table.

#include "akseq/play/lfo_forms.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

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

// The peak magnitude of a run of the form, in the table's own units.
std::int32_t peakOf(const akseq::play::LfoForm& f, std::size_t begin, std::size_t end) {
  std::int32_t peak = 0;
  for (std::size_t i = begin; i < end && i < f.count; ++i) {
    peak = std::max(peak, std::abs(static_cast<std::int32_t>(f.values[i])));
  }
  return peak;
}

}  // namespace

int main() {
  using namespace akseq::play;
  std::printf("lfo_forms: the FF7 driver's own LFO waveforms\n");

  std::printf("[1] every index 0..15 resolves, with the driver's aliases\n");
  {
    for (unsigned i = 0; i < 16; ++i) {
      check(lfoForm(i) != nullptr, "index " + std::to_string(i) + " resolves");
    }
    // The driver's index table aliases three entries. This is a fact about the driver, and it is the
    // kind of thing a transcription quietly gets wrong.
    check(lfoForm(0x0D) == lfoForm(0x09), "0x0D aliases 0x09");
    check(lfoForm(0x0E) == lfoForm(0x08), "0x0E aliases 0x08");
    check(lfoForm(0x0F) == lfoForm(0x09), "0x0F aliases 0x09");
    check(lfoForm(0x0D) != lfoForm(0x08), "and 0x0D is not 0x08");
    // Every shape index that occurs in the FF7 set must be carried: vibrato 6, 1, 3, 5, 0, 0x0A and
    // 0x0C (the full uncapped census, docs/10 section 10.4 - 0x0C is the noise form at five sites).
    for (unsigned i : {6u, 1u, 3u, 5u, 0u, 0xAu, 0xCu}) {
      check(lfoFormAvailable(i), "shape " + std::to_string(i) + " used by FF7 is available");
    }
  }

  std::printf("[2] every form's loop point is inside its own table\n");
  {
    for (unsigned i = 0; i < 16; ++i) {
      const LfoForm* f = lfoForm(i);
      if (f == nullptr) continue;
      check(f->count >= 4, "index " + std::to_string(i) + " has data beyond the control sequence");
      check(f->loopStart < f->count - 3,
            "index " + std::to_string(i) + " loops from before its control sequence");
      // The control sequence must actually be `0, 0, negative`: that is the documented marker.
      check(f->values[f->count - 3] == 0 && f->values[f->count - 2] == 0,
            "index " + std::to_string(i) + " ends with the two-zero pointer-move prefix");
      check(f->values[f->count - 1] < 0, "index " + std::to_string(i) + " has a negative move");
      // And the move must land exactly on the loop start, which is the rule the whole thing rests on.
      check(static_cast<std::size_t>(static_cast<std::int32_t>(f->count - 3) + f->values[f->count - 1]) ==
                f->loopStart,
            "index " + std::to_string(i) + ": loopStart == controlIndex + offset");
    }
  }

  std::printf("[3] the shapes are the shapes, not something of the right length\n");
  {
    // 01 is a FULL square: a two-entry cycle of full-scale positive and negative.
    const LfoForm* square = lfoForm(1);
    check(square != nullptr && square->count - 3 == 2, "shape 1 has a two-entry cycle");
    if (square != nullptr) {
      check(square->value(0) == 0x7FFF && square->value(1) == -0x7FFF,
            "shape 1 alternates full-scale positive and negative");
      check(square->value(2) == 0x7FFF, "and wraps back to the start");
    }

    // 03 and 05 are HALF waves, and this is a correction to the shape names that were inferred before
    // the data was read. Both have three entries and loop from the second, so the cycle is two entries:
    // `0, 0x7FFF` and `0, -0x7FFF`. That is a half-wave, not the "square/plateau" and "inverted square"
    // the labels claimed - and 00 is the one that ends up a full square, after its staircase.
    const LfoForm* halfPositive = lfoForm(3);
    if (halfPositive != nullptr) {
      check(halfPositive->loopStart == 1, "shape 3 loops from its second entry");
      // The form opens with a lone 0x7FFF and then loops `0, 0x7FFF`. Reading value(0) as the loop's
      // first entry was wrong: value(0) is the form's own first entry, and the LOOP starts at index 1.
      check(halfPositive->value(0) == 0x7FFF && halfPositive->value(1) == 0 &&
                halfPositive->value(2) == 0x7FFF,
            "shape 3 is a half wave, positive");
    }
    const LfoForm* halfNegative = lfoForm(5);
    if (halfNegative != nullptr) {
      check(halfNegative->loopStart == 1, "shape 5 loops from its second entry");
      check(halfNegative->value(0) == -0x7FFF && halfNegative->value(1) == 0 &&
                halfNegative->value(2) == -0x7FFF,
            "shape 5 is a half wave, negative");
    }
    // And 00 ramps through a staircase and then sustains a FULL square. docs/82 section 1.2 measured the
    // driver's own table entry-for-entry: `8191, -8191, 16383, -16383, 24575, -24575, 32767, -32767`, loop
    // from entry 6 (the driver has a leading +8191 step; an earlier draft of docs/82 noted ours started at
    // -8191 and looped from 5 - that draft is superseded, and the loop pair {32767, -32767} is the same
    // either way). The table was corrected to the measured one; this expectation follows docs/82, not the
    // old header.
    const LfoForm* staircase = lfoForm(0);
    if (staircase != nullptr) {
      check(staircase->count - 3 == 8, "shape 0 has the measured eight-entry staircase");
      check(staircase->loopStart == 6, "shape 0 loops from the sixth entry (the measured loop point)");
      check(staircase->value(0) == 0x1FFF && staircase->value(1) == -0x1FFF,
            "shape 0 opens with the measured first staircase step, +8191 then -8191");
      check(staircase->value(2) == 0x3FFF && staircase->value(3) == -0x3FFF &&
                staircase->value(4) == 0x5FFF && staircase->value(5) == -0x5FFF,
            "shape 0 steps up 16383 and 24575 in the measured order, positive entry first");
      check(staircase->value(6) == 0x7FFF && staircase->value(7) == -0x7FFF,
            "shape 0 sustains a full square after the staircase");
    }

    // 09 is the triangle: rises to the peak, falls to the trough, 16 entries.
    const LfoForm* triangle = lfoForm(9);
    if (triangle != nullptr) {
      check(triangle->count - 3 == 16, "shape 9 is a sixteen-entry cycle");
      std::size_t peakAt = 0;
      for (std::size_t i = 0; i < 16; ++i) {
        if (triangle->value(static_cast<std::uint32_t>(i)) >
            triangle->value(static_cast<std::uint32_t>(peakAt))) {
          peakAt = i;
        }
      }
      check(peakAt == 4, "shape 9 peaks four entries into the cycle");
      check(triangle->value(4) == 0x7FFF, "shape 9 peaks at full scale");
      check(triangle->value(12) == -0x7FFF, "shape 9 troughs at full scale");
    }
  }

  std::printf("[4] the ramping forms ramp, then loop at full depth\n");
  {
    // This is the behaviour a sine cannot have, and the reason these tables are worth carrying.
    //
    // 06, 08 and 0A are each FOUR sub-cycles of increasing amplitude. The first sub-cycle peaks at
    // about a quarter of full scale and the last at full scale; the loop point starts inside the LAST
    // sub-cycle, so the ramp plays once and then sustains.
    struct Ramp {
      unsigned index;
      const char* label;
      std::size_t cycle;
    };
    const Ramp ramps[] = {{6, "sine", 39}, {8, "triangle", 16}, {0x0A, "sine", 20}};
    for (const Ramp& r : ramps) {
      const LfoForm* f = lfoForm(r.index);
      if (f == nullptr) {
        check(false, std::string("shape ") + std::to_string(r.index) + " is present");
        continue;
      }
      const std::size_t data = f->count - 3;
      check(data == r.cycle * 4, std::string("shape ") + std::to_string(r.index) +
                                     " is four sub-cycles of " + std::to_string(r.cycle));
      if (data != r.cycle * 4) continue;

      const std::int32_t first = peakOf(*f, 0, r.cycle);
      const std::int32_t last = peakOf(*f, data - r.cycle, data);
      std::printf("      shape %2u (%s): first sub-cycle peak 0x%04X, last 0x%04X, loop from %zu\n",
                  r.index, r.label, first, last, f->loopStart);

      // The ramp: each sub-cycle is louder than the one before, and the last is full scale.
      std::int32_t previous = 0;
      bool increasing = true;
      for (std::size_t c = 0; c < 4; ++c) {
        const std::int32_t peak = peakOf(*f, c * r.cycle, (c + 1) * r.cycle);
        if (peak <= previous) increasing = false;
        previous = peak;
      }
      check(increasing, std::string("shape ") + std::to_string(r.index) +
                            ": every sub-cycle is louder than the one before");
      check(last >= 0x7FFF, std::string("shape ") + std::to_string(r.index) +
                                ": the last sub-cycle reaches full scale");
      // And the loop runs in the LAST sub-cycle, which is what makes it sustain rather than restart
      // the ramp. Get this wrong and the vibrato would ramp forever and never settle.
      check(f->loopStart >= data - r.cycle, std::string("shape ") + std::to_string(r.index) +
                                                ": the loop point is inside the last sub-cycle");
      const std::int32_t loopPeak = peakOf(*f, f->loopStart, data);
      check(loopPeak >= 0x7FFF, std::string("shape ") + std::to_string(r.index) +
                                    ": the loop reaches full depth");
    }

    // 07 and 0B are the same waveforms with NO ramp: one cycle at full amplitude, looping from zero.
    for (unsigned index : {7u, 0xBu}) {
      const LfoForm* f = lfoForm(index);
      if (f == nullptr) continue;
      check(f->loopStart == 0, "shape " + std::to_string(index) + " loops from the start");
      check(peakOf(*f, 0, f->count - 3) >= 0x7FFF,
            "shape " + std::to_string(index) + " is full scale throughout");
    }
  }

  std::printf("[5] the sampled values are periodic and never leave the driver's range\n");
  {
    for (unsigned i = 0; i < 16; ++i) {
      const LfoForm* f = lfoForm(i);
      if (f == nullptr) continue;
      const std::size_t loopLength = f->count - 3 - f->loopStart;
      // Sampling far past the end must equal sampling the same phase at the start: the caller runs
      // this for the length of a note and must not walk off the table.
      for (std::size_t k = 0; k < loopLength * 3; k += 7) {
        if (f->value(static_cast<std::uint32_t>(f->loopStart + k)) !=
            f->value(static_cast<std::uint32_t>(f->loopStart + k + loopLength))) {
          check(false, "index " + std::to_string(i) + " repeats with its loop length");
          break;
        }
      }
      // A very large step must not overflow or read out of bounds.
      for (std::uint32_t step : {0u, 1u, 1000000u, static_cast<std::uint32_t>(0xFFFFFFF0u)}) {
        const std::int16_t v = f->value(step);
        check(v >= -0x8000 && v <= 0x7FFF,
              "index " + std::to_string(i) + " stays in range at step " + std::to_string(step));
      }
    }
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
