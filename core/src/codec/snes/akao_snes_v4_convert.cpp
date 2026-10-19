// Akao Sequencer - the AKAO SNES V4 (FF6) to FF7 converter. See the header for the rules this
// implements and for what Convert and Arrange each mean.

#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/chip/psx_reverb.h"
#include "akseq/chip/snes_echo.h"

#include "akseq/codec/snes/akao_snes_v1.h"  // kBpmPerPeriod: the FF7 player's own tempo conversion
// THE ADSR RATE TABLES ARE FF5'S, ON PURPOSE RATHER THAN DUPLICATED. `docs/46`'s SNES->PSX envelope
// conversion is a property of the S-DSP's field domains, which are IDENTICAL in V3 and V4: attack 4-bit,
// decay 3-bit, sustain rate 5-bit, sustain level 3-bit, at the same register bit positions. A second copy
// would be a second thing to keep in step, so this reads the one that exists. Nothing in FF5's converter is
// called -- the header is included for its `constexpr` tables.
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // kFf5AttackRateToFf7 / DecayRateToFf7 / SustainRateToFf7
#include "akseq/codec/snes/ff6_slot_map_generated.h"  // ff6SlotAdsrFor: the cartridge's per-slot envelope

#include <algorithm>
#include <cmath>
#include <set>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// THE SONG'S OWN ECHO ROUTING, from the per-track `0xC2` events this converter emits for the source's
// `$D4`/`$D5` echo on/off commands. That is the S-DSP's EON bit in the FF7-shaped model's vocabulary; it
// is the routing mask the model carries when no snapshot's instantaneous EON is at hand.
std::uint8_t echoRoutingMaskFromTracks(const Sequence& seq) {
  std::uint8_t mask = 0;
  for (std::size_t track = 0; track < seq.tracks.size() && track < 8; ++track) {
    for (const Event& event : seq.tracks[track].events) {
      if (event.opcode == 0xC2) {
        mask = static_cast<std::uint8_t>(mask | (1u << track));
        break;
      }
    }
  }
  return mask;
}

template <class T>
base::Result<T> fail(base::Code code, std::string detail) {
  base::Result<T> r;
  r.error.code = code;
  r.error.detail = std::move(detail);
  return r;
}

// FF7's eleven note lengths, from `akao::deltaTimeTable()` in index order.
constexpr std::array<int, 11> kFf7Lengths = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

// FF6's ladder, in FF6's INDEX order (docs/49 section 5). The fallback copy; the decoder reads the
// driver's own table from the ROM.
constexpr std::array<std::uint8_t, 14> kFf6Ladder = {0xC0, 0x60, 0x40, 0x48, 0x30, 0x20,
                                                     0x24, 0x18, 0x10, 0x0C, 0x08, 0x06,
                                                     0x04, 0x03};

// Every drop, fold and clamp, counted rather than silent.
struct Tally {
  std::map<std::string, std::size_t> counts;
  void bump(const char* what) { ++counts[what]; }
};

enum class Kind { Note, Tie, Rest };

// One track under construction. Everything that varies as the walk proceeds lives here, so no state can
// leak from one track into the next.
struct Build {
  Track* ff7 = nullptr;
  std::int32_t tick = 0;
  int octave = 0;
  bool sawOctave = false;
  int expression = -1;
  bool anchoredExpression = false;
  bool haveSounding = false;
  bool echoed = false;   // has this track asked for echo (Rule E-1's per-track fact)
  // FF7's slur state as THIS track has it, so the `0xCC`/`0xCD` pair is emitted once per run rather than at
  // every note. Rule S-1: FF6's slur (`$E4`) and legato (`$E6`) are a KEY-ON SUPPRESSION, which is exactly
  // what `0xCC` means in the target, so the run becomes state and not a note length.
  bool slurEmitted = false;
  // `0xD0 LegatoOn` in force for this track: the FF6 flag's HOLD, which keeps a note uncut without removing
  // its attack. Distinct from `slurEmitted` because FF7 separates the two and the reference MIDI needs both.
  bool legatoEmitted = false;

  void pushRaw(std::uint8_t opcode, Category cat, const char* mnemonic,
               std::initializer_list<std::uint8_t> raw) {
    Event e;
    e.opcode = opcode;
    e.category = cat;
    e.mnemonic = mnemonic;
    e.tick = tick;
    e.operandBytes = static_cast<std::uint8_t>(raw.size());
    std::size_t i = 0;
    for (std::uint8_t value : raw) {
      if (i < e.raw.size()) e.raw[static_cast<std::size_t>(i++)] = value;
    }
    if (e.operandBytes == 1) {
      e.operand = e.raw[0];
      e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
    } else if (e.operandBytes == 2) {
      const std::uint16_t v = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      e.operand = v;
      e.signedOperand = static_cast<std::int16_t>(v);
    }
    ff7->events.push_back(e);
  }

  // A note, tie or rest. FF7's tie carries no pitch of its own: it extends the note before it.
  //
  // `slurred` IS THE TARGET'S OWN LAW, not a preference: `akao_seq.cpp` applies the driver's two-tick
  // note-off cut only `if (!slur && !legato)`, so an event written while `0xCC`/`0xD0` is in force keeps its
  // FULL written span in the model. Emitting `ticks - 2` inside a slur run would leave the previous note
  // ending two ticks before the slurred note begins, and then neither `player.cpp` ("is a note still
  // sounding to bend from") nor `edit::slur_spans` would find the slur at all — the opcode would be there
  // and the slur would not. The state is the one in force WHEN THE EVENT IS REACHED, which is why the caller
  // passes the post-transition value.
  void pushNote(std::uint8_t opcode, Category cat, const char* mnemonic, int ticks, int key,
                bool slurred = false) {
    Event e;
    e.opcode = opcode;
    e.category = cat;
    e.mnemonic = mnemonic;
    e.tick = tick;
    e.deltaTime = ticks;
    e.duration = slurred ? std::max(ticks, 0) : std::max(ticks - 2, 0);
    e.key = key;
    e.operandBytes = 0;
    ff7->events.push_back(e);
    tick += ticks;
  }
};

// The octave register is written before the FIRST note of every track even when it is 0, because relying
// on the decoder's implicit initial octave leaves the stream ambiguous to a reader that asks "was this
// note emitted before its octave was known?".
void ensureOctave(Build& build, int octave) {
  if (build.sawOctave && build.octave == octave) return;
  build.pushRaw(0xA5, Category::Control, "Octave", {static_cast<std::uint8_t>(octave & 0xFF)});
  build.octave = octave;
  build.sawOctave = true;
}

// An expression fade with no stated starting point runs from whatever the player last held; this tree
// shipped that bug once, so the anchor is emitted explicitly.
void anchorExpression(Build& build, Tally& tally) {
  if (build.anchoredExpression) return;
  std::uint8_t value = 127;
  if (build.expression >= 0) {
    value = static_cast<std::uint8_t>(build.expression);
  } else {
    tally.bump("expression fade with no preceding Volume: anchored at full (127)");
  }
  build.pushRaw(0xA8, Category::Control, "Expression", {value});
  build.anchoredExpression = true;
}

// FF6's volume is 7-bit in the driver (`a & $7F`), and FF7's 0xA3 is 7-bit too, so this is a copy rather
// than a scale - unlike FF5, whose volume goes through an `LSR A` on the way to the register.
std::uint8_t volumeToFf7(std::uint8_t ff6Volume) noexcept { return ff6Volume & 0x7F; }

// FF6's pan handler does `a << 1` into the accumulator, so the operand is a 7-bit value and FF7's pan is
// 7-bit as well.
std::uint8_t panToFf7(std::uint8_t ff6Pan) noexcept { return ff6Pan & 0x7F; }

// FF6's LFO DEPTH -> FF7's, AND THIS IS A MEASURED ANCHOR RATHER THAN A COPY.
//
// WHY THE COPY WAS CATASTROPHIC: FF7's depth operand is a BITFIELD. `player.cpp:1435` reads
//
//     centsRange = (raw & 0x80) ? 840.0 : 65.1;
//     fraction   = (raw & 0x7F) / 128.0;
//
// so BIT 7 SELECTS A 13x WIDER RANGE. FF6's depth values reach 255 (`0xFF`, bit 7 set), and copying one
// emitted 840 * 127/128 = **833 cents peak-to-peak** -- nearly an octave of vibrato. The user heard it as
// "comically deep", and it is the loudest defect this converter had. THE CLAMP BELOW IS THE FIX FOR THAT,
// and it is the one part of this function that is not an estimate: bit 7 must never be set, because no FF6
// operand is an amplitude in two ranges.
//
// WHAT THE ANCHOR IS, AND WHAT IT IS NOT. FF7's own standard is `kFf7DefaultVibratoDepth` = 20, which in
// the narrow branch is 65.1 * 20/128 = **10.17 cents peak-to-peak** -- a documented, hardware-calibrated
// figure. FF6's depth operand is the DIVISOR in the rate law (see the role note on `Ff6LfoSetting`), and the
// corpus's common values are 12, 18, 20, 22 and 24, with the mode in that range. So the usable anchor is:
// **the corpus's common depths and FF7's standard depth are the same kind of value, and the conversion maps
// the common band onto FF7's standard rather than pretending to know a cents-per-unit law.**
//
// THE "71.5 CENTS" FIGURE THIS FUNCTION USED TO ANCHOR ON HAS BEEN RETRACTED. It came from an
// autocorrelation over the dense `216 uh` trace, and re-measuring the same trace directly shows the material
// does not support it: after excluding note changes and portamento, the oscillating windows are carried by
// voices whose pitch moves by **1-2 register units** (65315 -> 65322 over a 1,400-frame half period), which
// is on the order of a CENT, not 71.5. The autocorrelation was reporting a real regularity at ~0.75 on a
// signal whose whole variance is about one cent, so its "peak-to-peak" was noise blown up by a near-perfect
// fit -- exactly the class of error docs/50 section 10.2 records for the 2-frame stride, in the other
// direction. The old code therefore emitted FF7 depth 70 (35.6 cents) for FF6 depth 239, about **35x too
// deep**, which is the same complaint the copy had.
//
// SO THE LAW IS A CHOICE WITH A STATED BOUND, not a derived scale: FF6's common band (<= 32) maps to FF7's
// standard 20, deeper FF6 values scale up linearly to the narrow branch's ceiling, and the clamp to 127
// keeps bit 7 clear. `docs/50` section 2.2 already carries "the cents-per-depth-unit relation is not
// established" as an open question, and this is the conversion that does not pretend otherwise.
constexpr int kFf7DepthAtFf6CommonDepth = kFf7DefaultVibratoDepth;  // 20, FF7's own standard
constexpr int kFf6DepthCommonBand = 32;                             // the corpus's common depths top out here
constexpr int kFf6DepthFullScale = 128;   // depths at or above this get the narrow branch's ceiling
constexpr int kFf7DepthMaxWithoutWideRange = 127;

[[nodiscard]] std::uint8_t ff6DepthToFf7(std::uint8_t ff6Depth, Tally& tally) {
  // THE DEPTH IS MEASURED NOW, ON BOTH SIDES -- AND MY FIRST CALIBRATION OF IT WAS TOO DEEP, WHICH THE USER
  // CAUGHT BY EAR: "something seemed very slightly off for me ... ours seems slightly fast, and slightly deep".
  //
  // THE USER'S OWN COMPARISON FILE (`cello_comparison_vibrato.wav`: take 1 ours, take 2 ChipSynth SFC) settles
  // it. On the windows whose vibrato sidebands are SYMMETRIC -- i.e. a clean vibrato with no note change
  // inside -- two independent methods agree on the rate and on the depth:
  //
  //     method            ours                     ChipSynth SFC
  //     sidebands         6.25 Hz / 60-71 cents    5.62-5.67 Hz / 25-29 cents
  //     autocorrelation   6.18-6.30 Hz             5.93 Hz
  //
  // So the rate is right within the target's grid (FF7's `6.25 / code` cannot express 5.6 Hz; code 1 = 6.25 is
  // the nearest, +10 %, and that is the FF7 player's limit, not ours). THE DEPTH WAS 2.3x TOO DEEP: 63 -> 27.
  //
  // WHY THE FIRST NUMBER WAS WRONG. It came from the Mesen pitch trace, which reported 57-71 cents on `118
  // Gau` -- but that window was chosen as "pitch within 6 % (+/-100 cents) of its start", which a PORTAMENTO
  // fits as well as a vibrato does. The audio measurement cannot be fooled that way, and the SFC take is
  // hardware: ~27 cents is the number to hit.
  //
  // THE RELATION ON OUR SIDE, unchanged and confirmed by a render: `player.cpp`'s narrow branch is
  // `65.1 * (raw & 0x7F) / 128` cents PEAK, i.e. 1.017 cents peak to peak per unit. 27 units -> ~27 cents.
  // FF6's depth is the DIVISOR in the driver's law, so the mapping runs the other way, and `k / depth` with
  // k = 18 * 27 keeps the one audio-measured point and gives the shape its own law implies.
  constexpr int kFf6DepthToFf7Numerator = 18 * 27;
  int depth = 0;
  if (ff6Depth <= 0) {
    // Depth 0 would divide by zero in the driver's rate law; the driver guards it. Treat it as the deepest
    // end and COUNT it rather than emitting a zero depth, which FF7's player ignores (`cue.a > 0`).
    depth = kFf7DepthMaxWithoutWideRange;
    ++tally.counts["an LFO depth of 0, which the driver's own law guards, mapped to the target's maximum"];
  } else {
    depth = kFf6DepthToFf7Numerator / static_cast<int>(ff6Depth);
    ++tally.counts["an LFO depth converted through the measured cents-per-unit relation (docs/50 s2.2)"];
  }
  if (depth > kFf7DepthMaxWithoutWideRange) {
    depth = kFf7DepthMaxWithoutWideRange;
    ++tally.counts["an LFO depth CLAMPED below FF7's 840-cent branch (bit 7)"];
  }
  if (depth < 1) depth = 1;
  return static_cast<std::uint8_t>(depth);
}

// Emit one FF6 note/rest/tie as one or two FF7 events. `kind` decides what the PARTS mean: a split note
// is note + TIE, a split rest is rest + rest, a split tie is tie + tie. `slurred` is the target's slur state
// as of this event — see `Build::pushNote`, where it decides whether the two-tick cut applies.
void emitNoteLike(Build& build, int ff6Ticks, Kind kind, int key, bool slurred, Tally& tally) {
  const Ff6LengthSplit split = ff6SplitNoteLength(ff6Ticks);
  const int parts = split.parts > 0 ? split.parts : 1;
  if (split.parts <= 0) tally.bump("a duration the FF7 length table cannot express");
  for (int part = 0; part < parts; ++part) {
    const int index = split.parts > 0 ? split.index[part] : 0;
    const int ticks = split.parts > 0 ? split.ticks[part] : std::max(1, ff6Ticks);

    if (kind == Kind::Note && part == 0) {
      const int clamped = std::clamp(key, 0, kFf6Ff7KeyMax);
      if (clamped != key) tally.bump("note key clamped to FF7's 191 ceiling");
      ensureOctave(build, clamped / 12);
      build.pushNote(ff6Ff7NoteOpcode(clamped, index), Category::Note, "Note", ticks, clamped, slurred);
      build.haveSounding = true;
    } else if (kind == Kind::Rest) {
      build.pushNote(ff6Ff7RestOpcode(index), Category::Rest, "Rest", ticks, -1, slurred);
      build.haveSounding = false;
    } else {
      // A tie extends the note before it. With nothing sounding it cannot, so it becomes a rest and is
      // counted - the same decision FF5's converter makes and for the same reason.
      if (!build.haveSounding) {
        tally.bump("a tie with no preceding sounding note became a rest");
        build.pushNote(ff6Ff7RestOpcode(index), Category::Rest, "Rest", ticks, -1, slurred);
      } else {
        build.pushNote(ff6Ff7TieOpcode(index), Category::Tie, "Tie", ticks, -1, slurred);
      }
    }
  }
}

// How many ticks one FF7 length index carries. Used by the split below and by its test.
[[nodiscard]] int ff7TicksForIndex(std::size_t index) noexcept {
  return index < kFf7Lengths.size() ? kFf7Lengths[index] : 0;
}

}  // namespace

std::span<const std::uint8_t> ff6DocumentedConvertNoteLengths() noexcept { return kFf6Ladder; }

Ff6LengthSplit ff6SplitNoteLength(int length) noexcept {
  Ff6LengthSplit out;
  if (length <= 0) return out;
  // ONE FF7 LENGTH, EXACT.
  for (std::size_t i = 0; i < kFf7Lengths.size(); ++i) {
    if (kFf7Lengths[i] == length) {
      out.parts = 1;
      out.ticks[0] = length;
      out.index[0] = static_cast<int>(i);
      return out;
    }
  }
  // TWO LENGTHS. The largest that fits, then the remainder when FF7 has it exactly. FF7's set is
  // {192,96,48,32,24,16,12,8,6,4,3}; FF6's is {192,96,64,72,48,32,36,24,16,12,8,6,4,3}. The four that are
  // absent from FF7 are 64, 72 and 36, and each is the exact sum of two FF7 lengths:
  //     64 = 48 + 16      72 = 48 + 24      36 = 32 + 4
  // so no length is rounded and the clock never drifts.
  int bestTicks = 0;
  std::size_t bestIndex = 0;
  for (std::size_t i = 0; i < kFf7Lengths.size(); ++i) {
    if (kFf7Lengths[i] <= length && kFf7Lengths[i] > bestTicks) {
      bestTicks = kFf7Lengths[i];
      bestIndex = i;
    }
  }
  const int remainder = length - bestTicks;
  for (std::size_t i = 0; i < kFf7Lengths.size(); ++i) {
    if (kFf7Lengths[i] == remainder) {
      out.parts = 2;
      out.ticks[0] = bestTicks;
      out.index[0] = static_cast<int>(bestIndex);
      out.ticks[1] = remainder;
      out.index[1] = static_cast<int>(i);
      return out;
    }
  }
  // NOT EXPRESSIBLE. Reported as a single part so the caller can count it rather than drop the note.
  out.parts = 1;
  out.ticks[0] = std::max(1, length);
  out.index[0] = 0;
  return out;
}

// --- the LFO (Rules V-1, V-2, V-3) -----------------------------------------------------------

Ff6LfoConversion ff6ConvertLfoRate(int rate) noexcept {
  Ff6LfoConversion out;
  if (rate < 0) return out;
  out.valid = true;
  // FF6's physical law. A LARGER FF6 rate is a FASTER LFO. This overload is the `depth = 255` case, which
  // docs/50 section 2.1 derives as the clean linear form; `ff6ConvertLfoRateWithDepth` is the general one.
  out.sourceHz = kFf6LfoHzPerRateStep * static_cast<double>(rate + 1);

  // FF7's audible rate is 243.858 / (code x loopEntries) - one table entry per `rate` effects clocks
  // (docs/82 section 1.1, measured), and this converter's callers emit SHAPE 0, whose loop is TWO
  // entries (kForm00's loop {+full, -full}). The old `6.25 / code` grid assumed shape 6's 39-entry
  // loop and rendered ~19x too fast on the real driver and in our player alike.
  constexpr int kShape0LoopEntries = 2;
  const double wanted = (kFf7LfoHzAtRate1 * 39.0) / (out.sourceHz * kShape0LoopEntries);
  int code = static_cast<int>(std::lround(wanted));
  // A rate code is a byte; the ceiling is 255, whose frequency is 0.0245 Hz. FF6's slowest is 0.144 Hz,
  // so the slow end FITS here (it did not fit FF4 - docs/50 section 13 records that direction).
  if (code > kFf7LfoMaxRate) {
    code = kFf7LfoMaxRate;
    out.clamped = true;
  }
  if (code < kFf7LfoMinRate) {
    code = kFf7LfoMinRate;
    out.clamped = true;
  }
  out.targetRate = code;
  out.targetHz = (kFf7LfoHzAtRate1 * 39.0) / (static_cast<double>(code) * kShape0LoopEntries);
  out.errorHz = out.targetHz - out.sourceHz;
  // In cents, because that is how a rate error is heard: a 5 % rate difference is about 84 cents of
  // modulation speed and is audible in a sustained note, while the same 5 % in absolute Hz is not a
  // number anyone can judge.
  if (out.sourceHz > 0.0) {
    out.errorCents = 1200.0 * std::log2(out.targetHz / out.sourceHz);
  }
  return out;
}

Ff6LfoConversion ff6ConvertLfoRateWithDepth(int rate, int depth) noexcept {
  Ff6LfoConversion out;
  if (rate < 0) return out;
  out.valid = true;
  // THE DRIVER'S OWN `$133C`, step for step, INCLUDING the arithmetic that makes it non-linear:
  //
  //     A = (rate & $3F) + 1 ;  YA = A << 8 ;  if depth != 0: YA /= depth ;  (YA >> 2) << 2 ;  min 4
  //
  // The `>>2 / <<2` pair CLEARS THE LOW TWO BITS rather than rounding, and the driver raises a zero result to
  // 4 - both are visible in the code (docs/50 section 2.1) and both are reproduced here rather than smoothed
  // into a formula, because at the corpus's depths they are the difference between a vibrato and a siren.
  const int masked = (rate & 0x3F) + 1;
  std::int64_t increment = static_cast<std::int64_t>(masked) << 8;
  if (depth != 0) increment /= depth;
  increment &= ~static_cast<std::int64_t>(3);
  if (increment == 0) increment = 4;

  // ONE PHASE STEP PER STEP EVENT, and the phase word is 16 bits: the accumulator adds `increment` and the
  // driver's triangle negates the output at each half period, so one full cycle is TWO wraps --
  // `2 x 65536 = kFf6LfoPhaseWord`. The step rate is `kFf6LfoStepHz`, which is MEASURED (0.4847 Hz at
  // increment 512), NOT the SPC700 timer -- see that constant's comment and docs/49 R-1 for the
  // unexplained 3.366x between the driver's started timer and the LFO's actual step rate.
  out.sourceHz = static_cast<double>(increment) * kFf6LfoStepHz / kFf6LfoPhaseWord;

  // Loop-aware like the sibling above: the convert path emits shape 0, whose loop is two entries.
  constexpr int kShape0LoopEntries = 2;
  const double wanted = (kFf7LfoHzAtRate1 * 39.0) / (out.sourceHz * kShape0LoopEntries);
  int code = static_cast<int>(std::lround(wanted));
  if (code > kFf7LfoMaxRate) {
    code = kFf7LfoMaxRate;
    out.clamped = true;
  }
  if (code < kFf7LfoMinRate) {
    code = kFf7LfoMinRate;
    out.clamped = true;
  }
  out.targetRate = code;
  out.targetHz = (kFf7LfoHzAtRate1 * 39.0) / (static_cast<double>(code) * kShape0LoopEntries);
  out.errorHz = out.targetHz - out.sourceHz;
  if (out.sourceHz > 0.0) {
    out.errorCents = 1200.0 * std::log2(out.targetHz / out.sourceHz);
  }
  return out;
}

int ff6ConvertLfoDelay(int delayTicks, double targetTickHz) noexcept {
  if (delayTicks <= 0) return 0;
  if (targetTickHz <= 0.0) return delayTicks;  // no target rate: keep the code rather than invent one
  // Rule V-3: through SECONDS, never as a raw code. FF6's tick is 36.8664 Hz against FF5/FF4's 36.3636,
  // and FF7's is the master tick - a 1.4 % error that compounds with the note length.
  const double seconds = static_cast<double>(delayTicks) / kFf6DelayTickHz;
  return static_cast<int>(std::lround(seconds * targetTickHz));
}

// --- the tempo law ---------------------------------------------------------------------------

double ff6BpmForTempoOperand(int operand) noexcept {
  if (operand <= 0) return 0.0;
  // VGMTRANS' LAW, UNMODIFIED, WITH FF6'S TIMER TARGET. This is FF5's expression exactly -- its final
  // line, after that file's long record of what was tried and withdrawn:
  //
  //     BPM = 60000000 / (SEQ_PPQN * (125 * TIMER0_FREQUENCY) * overflowsPerTick) * (operand / 256)
  //
  //     SEQ_PPQN = 48,  TIMER0_FREQUENCY = $27 for V4 ($24 for V1-V3),  overflowsPerTick = 1
  //
  // THREE WRONG ANSWERS WERE PRODUCED HERE BEFORE THIS ONE, and the sequence is worth recording because
  // each looked reasonable in isolation:
  //
  //   1. THE CLAMP, which is what the import report exposed: with a divisor of four, `316 The Prelude`'s
  //      operand 75 computed 446 BPM, `ff6PeriodForTempoOperand` saturated the FF7 header's 16-bit period
  //      at 65535, and the readback printed "304.82 BPM" for EVERY song regardless of operand. A clamped
  //      period is a silently wrong tempo that looks like a working import, which is why the corpus-wide
  //      evaluation in `tools/ff6census` now prints the law at every operand the corpus names and counts
  //      how many clamp -- that count is 27 of 30 before this fix and 0 after.
  //
  //   2. "THE TARGET BYTE IS THE SCALE, NOT A FREQUENCY" -- a reading of FF5's `kFf5Timer0Hz = 125 * 0x24`
  //      as though 4500 were a dimensionless scale. It is a frequency-like product; the misreading changed
  //      the result by a factor of a hundred in the other direction.
  //
  //   3. THE DIVISION OF FOUR, which is the subtle one and is FF5's own warning: that file carries a
  //      division by four, and then records that IT WAS REVERTED. The onset grid that "verified" it came
  //      from a detector sampling the DSP about twice per frame against a sequencer running sixty, so it
  //      undercounted by exactly the ratio it then "measured"; operand 28 gave SEVEN BPM and the user
  //      reported "tempos are broken". FF5's guard that pinned the four passed for the wrong side. **A
  //      number derived from its own assumption is not a measurement**, and reintroducing it here would
  //      have been copying a withdrawn guess because its comment read confidently.
  //
  // WHAT THIS LEAVES OPEN IS THE LAW'S SHAPE, NOT ITS SLOPE, and that is FF5's honest state too: FF6's
  // operands run 20..200, and at this scale they span 68 BPM to 681 BPM -- the top of which is not music.
  // A law linear in the operand cannot span that range, which is exactly what FF5's file records. So the
  // slope is VGMTrans' and the SHAPE is a known open question, not a claim.
  constexpr double kSeqPpqn = 48.0;             // VGMTrans SEQ_PPQN
  constexpr double kTimer0Frequency = 0x27;     // VGMTrans TIMER0_FREQUENCY for AKAO V4 (FF6)
  constexpr double kTimerOverflowsPerTick = 1.0;
  return 60000000.0 / (kSeqPpqn * (125.0 * kTimer0Frequency) * kTimerOverflowsPerTick) *
         (static_cast<double>(operand) / 256.0);
}

std::uint16_t ff6PeriodForTempoOperand(int operand) noexcept {
  const double bpm = ff6BpmForTempoOperand(operand);
  if (bpm <= 0.0) return 0;
  // The INVERSE OF THE PLAYER'S OWN LAW, `bpm = period * kBpmPerPeriod`. Not `60000000 / (bpm * 48)`,
  // which `akao_snes_v1.h` records as wrong: it is not the inverse of the formula the player uses and it
  // puts a 120 BPM song about a semitone and a half's worth of speed away from where it belongs.
  const double period = bpm / akseq::codec::snes::kBpmPerPeriod;
  if (period <= 0.0) return 0;
  if (period > 65535.0) return 65535;
  return static_cast<std::uint16_t>(std::lround(period));
}

// --- the census ------------------------------------------------------------------------------

Ff6ConvertCensus ff6CensusForConversion(const Ff6Song& song) {
  return ff6CensusForConversion(song, Ff6ConvertOptions{});
}

Ff6ConvertCensus ff6CensusForConversion(const Ff6Song& song, const Ff6ConvertOptions&) {
  Ff6ConvertCensus out;
  out.tracks = song.tracks.size();
  for (const Ff6Track& track : song.tracks) {
    if (track.end == Ff6TrackEnd::NotStarted) continue;
    switch (track.end) {
      case Ff6TrackEnd::End:
      case Ff6TrackEnd::GotoLoop:
      case Ff6TrackEnd::BreakCycle: ++out.reachedEnd; break;
      case Ff6TrackEnd::CpuJump: ++out.stoppedOnCpuJump; break;
      case Ff6TrackEnd::BudgetExhausted: ++out.budgetExhausted; break;
      default: break;
    }
    if (track.echoOn) ++out.tracksWithEcho; else ++out.tracksWithoutEcho;

    bool sounding = false;
    for (const Ff6Note& note : track.notes) {
      out.totalTicks += note.duration;
      switch (note.cls) {
        case Ff6NoteClass::Note: ++out.notes; break;
        case Ff6NoteClass::Index12:
          if (kFf6Index12IsTie) ++out.ties; else ++out.rests;
          break;
        case Ff6NoteClass::Index13:
          if (kFf6Index12IsTie) ++out.rests; else ++out.ties;
          break;
      }
      if (note.slur) ++out.notesUnderSlur;
      if (note.legato) ++out.notesUnderLegato;

      const bool isTie = (note.cls == Ff6NoteClass::Index12) == kFf6Index12IsTie;
      const bool isRest = (note.cls == Ff6NoteClass::Index13) == kFf6Index12IsTie;
      const Kind kind = isRest ? Kind::Rest : (isTie ? Kind::Tie : Kind::Note);
      if (kind == Kind::Tie && !sounding) ++out.tieWithNoPrecedingNote;

      const Ff6LengthSplit split = ff6SplitNoteLength(note.duration);
      if (split.parts <= 0) ++out.undecomposable;
      out.noteEvents += static_cast<std::size_t>(split.parts > 0 ? split.parts : 1);
      out.emittedTicks += split.parts > 0 ? (split.ticks[0] + split.ticks[1]) : std::max(1, note.duration);

      if (kind == Kind::Note) sounding = true;
      if (kind == Kind::Rest) sounding = false;
    }
    for (const Ff6Event& ev : track.events) {
      ++out.commandCounts[ev.opcode];
      if (ev.opcode == 0xDC) ++out.programOperands[ev.raw[0]];
    }
    for (const Ff6LfoSetting& lfo : track.vibrato) {
      ++out.vibratoConverted;
      const Ff6LfoConversion c = ff6ConvertLfoRateWithDepth(lfo.rate, lfo.depth);
      if (c.valid) out.worstLfoErrorCents = std::max(out.worstLfoErrorCents, std::abs(c.errorCents));
    }
    for (const Ff6LfoSetting& lfo : track.tremolo) {
      ++out.tremoloConverted;
      const Ff6LfoConversion c = ff6ConvertLfoRateWithDepth(lfo.rate, lfo.depth);
      if (c.valid) out.worstLfoErrorCents = std::max(out.worstLfoErrorCents, std::abs(c.errorCents));
    }
  }
  return out;
}

// --- the emitter -----------------------------------------------------------------------------

namespace {

// THE SONG'S OWN EVENTS AND NOTES, IN TICK ORDER, as one stream. The decoder keeps them in two lists
// because they answer different questions; the emitter needs the order they HAPPEN in, which is what a
// sequence is. Ties are broken by address, so the order is a property of the ROM rather than of which
// vector happened to be walked first.
struct MergeItem {
  std::int32_t tick = 0;
  std::uint32_t address = 0;
  std::uint32_t order = 0;  // execution order from the decoder; the sort key within a tick
  bool isNote = false;
  const Ff6Note* note = nullptr;
  const Ff6Event* event = nullptr;
};

std::vector<MergeItem> mergedTimeline(const Ff6Track& track) {
  std::vector<MergeItem> out;
  out.reserve(track.notes.size() + track.events.size());
  for (const Ff6Note& n : track.notes) {
    MergeItem item;
    item.tick = n.tick;
    item.address = n.address;
    item.order = n.order;
    item.isNote = true;
    item.note = &n;
    out.push_back(item);
  }
  for (const Ff6Event& e : track.events) {
    MergeItem item;
    item.tick = e.tick;
    item.address = e.address;
    item.order = e.order;
    item.isNote = false;
    item.event = &e;
    out.push_back(item);
  }
  // ORDERED BY EXECUTION, NOT BY ADDRESS. FF6 does not keep a track's notes and its commands in one
  // contiguous run -- `303 The Fierce Battle` track 5 has the notes of a phrase at 0x093DD8..0x093DDF and
  // the commands beside them at 0x093E08..0x093E0D -- so sorting same-tick items by address put a `$C7
  // PanFade` AFTER the note it precedes in the driver's own order. That, plus `pushNote`'s `tick += ticks`,
  // stamped the pan fade at the note's END: the note played in the old pan and the change landed on the next
  // one. The user's report, verbatim: "when a note plays, the pan plays for a few ticks in the original
  // panning position it was in before the note plays and changes the pan".
  std::stable_sort(out.begin(), out.end(), [](const MergeItem& a, const MergeItem& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.order < b.order;
  });
  return out;
}

// Lay the converted tracks out so every byte of the event region is claimed by exactly one event and
// `akao::encode()` can reproduce the sequence from the model alone. The cursor arithmetic is v1's, because
// it is the encoder's contract rather than a preference: `encode()` refuses a byte that no event claims
// and refuses two events that claim the same one.
base::Result<bool> layOutSequence(Sequence& seq) {
  const std::size_t trackCount = seq.tracks.size();
  if (trackCount == 0 || trackCount > static_cast<std::size_t>(akseq::codec::akao::kMaxTracks)) {
    return fail<bool>(base::Code::CorruptHeader,
                      "the converted song has " + std::to_string(trackCount) +
                          " track(s), which the FF7 model cannot hold");
  }
  std::uint32_t cursor = akseq::codec::akao::kTrackPointerTable +
                         static_cast<std::uint32_t>(trackCount) *
                             static_cast<std::uint32_t>(akseq::codec::akao::kTrackPointerSize);
  for (Track& track : seq.tracks) {
    track.offset = cursor;
    for (Event& event : track.events) {
      event.offset = cursor;
      cursor += 1u + event.operandBytes;
    }
  }
  if (cursor > 0xFFFFu) {
    return fail<bool>(base::Code::EventLimit,
                      "the converted sequence needs " + std::to_string(cursor) +
                          " bytes, and the FF7 header's 16-bit size field cannot express more than 65535");
  }
  seq.length = cursor;
  seq.size = static_cast<std::uint16_t>(cursor - 0x10u);
  for (Track& track : seq.tracks) track.reachedEnd = true;
  base::Result<bool> out;
  out.value = true;
  return out;
}

}  // namespace

base::Result<Sequence> convertFf6SongToFf7(const Ff6Song& song, const Ff6ConvertOptions& options) {
  if (song.tracks.empty()) {
    return fail<Sequence>(base::Code::NoSequence, "the decoded FF6 song has no tracks");
  }
  if (song.tracks.size() > static_cast<std::size_t>(akseq::codec::akao::kMaxTracks)) {
    return fail<Sequence>(base::Code::CorruptHeader,
                          "the decoded song has " + std::to_string(song.tracks.size()) +
                              " tracks; FF7's trackBits cannot hold more than " +
                              std::to_string(akseq::codec::akao::kMaxTracks));
  }

  Sequence seq;
  seq.offset = 0;
  seq.vma = 0;
  seq.ppqn = akseq::codec::akao::kPpqn;
  seq.id = static_cast<std::uint16_t>(options.songId);
  seq.trackBits = (1u << song.tracks.size()) - 1u;
  if (options.deriveReverbFromEcho) {
    const chip::PsxReverbChoice echo = chip::psxReverbFromEchoDelay(0, options.echoDelayMs);
    seq.reverbType = static_cast<std::uint16_t>(echo.reverbType);
  } else {
    seq.reverbType = static_cast<std::uint16_t>(std::clamp(options.reverbType, 0, 65535));
  }
  seq.diagnostics.push_back(options.arrange
                                ? "ARRANGE: FF6's LFO settings were discarded and FF7's default vibrato "
                                  "was used, which is what 'as if you were listening to it in FF7 "
                                  "itself' means"
                                : "CONVERT: FF6's LFO settings were carried across through the driver's own "
                                  "coupled law (increment = ((rate + 1) x 256 / depth) & ~3) with its rate "
                                  "calibrated on the cartridge (kFf6LfoStepHz), re-quantised into FF7's grid");
  seq.tracks.resize(song.tracks.size());

  Tally tally;
  // HOW MANY TRACKS GOT AN IN-STREAM LOOP. Reported through the diagnostics (a `tally` line) so a
  // regression to metadata-only is visible in the conversion's own output rather than only in the probe.
  std::size_t loopsEmitted = 0;
  // HOW MANY IN-STREAM TEMPO EVENTS WERE EMITTED. The source's `$F0` sites are the floor: every one
  // with a non-zero operand must become its own `0xE8`, so a shortfall is the dropped-change defect back.
  std::size_t tempoEventsEmitted = 0;
  // HOW MANY `$F1` TEMPO FADES WERE EMITTED. The source's `$F1` sites are the floor: 12 sites in 8 songs,
  // measured, so a shortfall is the dropped-tempo-fade defect returning.
  std::size_t tempoFadeEventsEmitted = 0;
  // HOW MANY FF7 ADSR EVENTS THE EXPLICIT `$DD`/`$DE`/`$DF`/`$E0` COMMANDS PRODUCED. Before this, the
  // answer was 0 for 739 source sites across 36 songs (they were dropped as one class).
  std::size_t adsrEventsEmitted = 0;
// AND THE ENVELOPES THAT CAME FROM THE CARTRIDGE'S PER-SLOT TABLE rather than from a command's operand.
// Counted apart because they answer a different question: `adsrEventsEmitted` is "did the sequence's ADSR
// commands survive", this is "did the slots' own envelopes reach the PSX side at all".
std::size_t adsrSlotEvents = 0;

  for (std::size_t t = 0; t < song.tracks.size(); ++t) {
    const Ff6Track& source = song.tracks[t];
    Build build;
    build.ff7 = &seq.tracks[t];
    build.octave = kFf6OctaveStartDefault;
    build.echoed = source.echoOn;
    if (source.echoOn) {
      build.pushRaw(0xC2, Category::Control, "ReverbOn", {});
    }

    if (t == 0) {
      // THE METER AND TEMPO PROLOGUE. FF6's driver has no time-signature command, and tools that
      // identify a sequence as AKAO look for 0xFD/0xFE near the tempo; without the pair a converted file
      // renders but is not recognised.
      build.pushRaw(0xFD, Category::Meter, "TimeSignature", {48, 4});
      build.pushRaw(0xFE, Category::Meter, "Measure", {1, 0});
      if (options.reverbDepth >= 0) {
        build.pushRaw(0xEA, Category::Control, "ReverbDepth",
                      {static_cast<std::uint8_t>(options.reverbDepth & 0xFF),
                       static_cast<std::uint8_t>((options.reverbDepth >> 8) & 0xFF)});
      }
      // A HEAD TEMPO IS ONLY WRITTEN WHEN THE SOURCE HAS NO `$F0` AT TICK 0, AND THAT IS THE FIX FOR
      // R-7. FF7's `0xE8 Tempo` is an IN-STREAM command -- `akao_seq.cpp` gives it two operands and the
      // Player reads it wherever it appears -- so it can change the tempo mid-song, and the header period
      // is only the INITIAL value. This comment used to say "AKAO's tempo is SEQUENCER state - one tempo
      // for the whole song", and the `$F0` case below DROPPED every change on that belief.
      //
      // THE BELIEF WAS WRONG, and FF5's converter in this same tree disproves it: it emits **211 `0xE8`
      // Tempo events over its 67 songs** (FF4's V1 emits 135 over 66). MEASURED on FF6 before this fix:
      // **390 `$F0` sites across the 77 songs, 77 emitted, 312 dropped** -- so a song that changes tempo
      // played EVERY section at its final tempo. That is the user's "the tempos are off".
      //
      // `song.tempoOperands.front()` is the FIRST `$F0` in stream order, so the head tempo carries the
      // tempo the song opens with rather than the one it ends on, and the `$F0` case in the stream loop
      // emits every site (including this one, at its own tick) so nothing is written twice.
      const bool tempoAtTickZero = !song.tempoOperands.empty() && song.tracks[0].events.size() > 0 &&
                                   source.events.front().opcode == 0xF0 && source.events.front().tick == 0;
      const int headTempo = song.tempoOperands.empty() ? 0 : song.tempoOperands.front();
      if (headTempo > 0 && !tempoAtTickZero) {
        const std::uint16_t period = ff6PeriodForTempoOperand(headTempo);
        build.pushRaw(0xE8, Category::Tempo, "Tempo",
                      {static_cast<std::uint8_t>(period & 0xFF),
                       static_cast<std::uint8_t>(period >> 8)});
        seq.diagnostics.push_back("head tempo: FF6 $F0 operand " + std::to_string(headTempo) + " -> " +
                                  std::to_string(static_cast<long long>(ff6BpmForTempoOperand(headTempo))) +
                                  " BPM, FF7 period " + std::to_string(period));
      } else if (headTempo == 0) {
        tally.bump("no $F0 in the stream: the FF7 header carries no tempo and the transport decides");
      }
      if (song.tempoChangeCount > 1) {
        tally.bump("a song with MORE THAN ONE $F0: EVERY one is now emitted as its own 0xE8 at its own "
                   "tick, so the tempo changes where the source changes it");
      }
      // Rule E-1: the echo decision is ONE global switch, and a song whose tracks disagree cannot be
      // represented by one. It says so rather than picking.
      if (options.echo == Ff6ConvertOptions::EchoPolicy::GlobalFromSong) {
        std::size_t withEcho = 0;
        std::size_t without = 0;
        for (const Ff6Track& tr : song.tracks) {
          if (tr.end == Ff6TrackEnd::NotStarted) continue;
          if (tr.echoOn) ++withEcho; else ++without;
        }
        if (withEcho > 0 && without > 0) {
          tally.bump("echo routing DISAGREES between tracks: FF7's 0xC2/0xC3 are global, so one switch "
                     "cannot represent it (Rule E-1)");
          seq.diagnostics.push_back(
              "echo: " + std::to_string(withEcho) + " track(s) ask for echo and " +
              std::to_string(without) +
              " do not. FF7's reverb send is GLOBAL and FF6's is per voice, so this song cannot be "
              "represented exactly; the global switch is on because more tracks ask for it than not.");
        }
      }
    }

    // ---- the track's own stream, in tick order -------------------------------------------------
    const std::vector<MergeItem> timeline = mergedTimeline(source);
    // THE LOOP'S EXISTENCE AND ITS TICK ARE TWO THINGS, and `loopTick > 0` conflated them until now: a
    // track whose `$F6` returns to its OWN FIRST BYTE has a loop point at tick 0, and the sentinel read
    // that as "this track does not loop", so the track was exported with loop metadata and no in-stream
    // `0xC8`/`0xCA` at all -- it played once and stopped. MEASURED (`tests/ff6_opcode_widths.cpp`, the
    // FF6 gate, after `akao_snes_v4.cpp` stopped stamping `loopTick` with the `$F6`'s own tick): 338 of
    // 458 looped tracks carried the pair, and the 120 missing were exactly the ones whose loop point is
    // tick 0. The tick was never the right flag; `Ff6TrackEnd::GotoLoop` is.
    const bool hasLoop = source.end == Ff6TrackEnd::GotoLoop;
    const std::uint32_t loopTick =
        hasLoop ? static_cast<std::uint32_t>(std::max(0, source.loopTick)) : 0;
    bool loopMarked = false;

    // ---- HOW AN FF6 FIGURE IS SPELLED IN FF7 ----------------------------------------------------------
    //
    // FF7 HAS TWO DIFFERENT OPCODES FOR THE TWO HALVES OF WHAT FF6'S FLAG DOES, and the user's reference
    // MIDI (`awakening_flute_whatitssupposedtobe.mid`, 28 notes) is the measurement that says so:
    //
    //   * the note an `$E4` arms ATTACKS but is not released, so its span still reaches the next note. That is
    //     `0xD0 LegatoOn` -- "do not cut the note", the envelope still restarts. (`akao_seq.cpp` already
    //     honours it for the span: the two-tick cut applies only `if (!slur && !legato)`.)
    //   * the notes after it are RETUNED into the voice that is still sounding. That is `0xCC`/`0xCD`, and
    //     `player.cpp` decides it with `slurOfTrack[t] && prevNoteEndOfTrack[t] >= e.tick`.
    //
    // Emitting only `0xCC` cannot say both: a note inside a slur window that follows a sounding note is
    // RETUNED, so an armed note placed inside one loses its attack -- which is why every earlier attempt
    // either attacked too much (fixed two-note windows) or slurred the whole line (sticky flag).
    //
    // The reference MIDI's articulation: attacks at ticks 0, 120, 144, 192, 240, 312, 384, 408, 432, 456,
    // 552, 576, 624, 672, 768 and retunes at 6, 168, 216, 264, 288, 360, 396, 420, 444, 582, 600, 648, 744 --
    // 15 attacks and 13 retunes over chains of 2-3 notes. The retunes are exactly the notes whose
    // predecessor's written end reaches their tick while the flag is set, and the attacks are the armed notes
    // plus every note whose predecessor has ended.
    const std::vector<Ff6Note>& notes = source.notes;
    const auto isRestByte = [](const Ff6Note& n) {
      return (n.cls == Ff6NoteClass::Index13) == kFf6Index12IsTie;
    };
    // `retune[i]`: this note retunes a voice that is still sounding instead of attacking it.
    //
    // A FIGURE BENDS EVERY NOTE IN IT, and the figure is what `$E4` .. `$E5` marks. Inside it a note retunes
    // when the note before it is still sounding (`>=`, the same comparison `player.cpp` uses); when the note
    // before it has ENDED the note RETRIGGERS even though the slur is still on -- the user's own description
    // of Gau's theme: "E4's a longer note and stops before the next note so the note retriggers ... because
    // note ends before next note plays, next note starts fresh with slur still on". The note a fresh `$E4`
    // introduces is the exception: it attacks, which is what the `$E4` is for.
    //
    // `$E6 LEGATOON IS A HOLD, NOT A BEND, AND THE USER'S EAR SETTLED IT: "In Kefka's theme the snare is
    // slurring when I think it actually uses legato, not slurring." Kefka's drum track is 38 `$E6` sites and
    // ZERO `$E4`, and it was emitting `0xCC SlurOn` in front of every abutting snare hit -- retuning a drum,
    // which is exactly what the user heard. So the retune set is `$E4`'s alone; `$E6` still emits the hold
    // (`0xD0`/`0xD1`, no two-tick cut) because that is what "legato" means in FF7's own vocabulary -- the
    // same split FF7 makes between `0xCC` (retune) and `0xD0` (do not cut).
    //
    // `slurRetune` (the one-shot gate's single note) is NOT what bounds this: the gate said which note the
    // driver's key-on decision touched, but the user hears the whole figure slide, and bounding it to one note
    // left the G#3 -> A3 bend out of Gau's theme.
    std::vector<char> retune(notes.size(), 0);
    for (std::size_t i = 0; i < notes.size(); ++i) {
      const Ff6Note& n = notes[i];
      if (n.cls != Ff6NoteClass::Note) continue;
      if (!n.slur) continue;    // only `$E4` bends; `$E6` holds and re-attacks
      if (n.slurArmed) continue;  // the note a fresh `$E4` introduced: it ATTACKS
      if (i == 0) continue;
      const Ff6Note& prev = notes[i - 1];
      if (isRestByte(prev)) continue;
      if (prev.tick + prev.duration < n.tick) continue;  // the previous note has ended: fresh attack
      retune[i] = 1;
    }
    // KEYED BY THE NOTE'S OWN ROM ADDRESS, not by pointer arithmetic into `source.notes`. The reviewer named
    // the hazard and it is real: `&n - notes.data()` is only right if the timeline holds pointers into exactly
    // this vector in this order, and a filtered or copied note list would silently index the wrong note -- a
    // slur figure drawn and sounded at the wrong place, with no error anywhere. Every note-class byte has its
    // own address, so the map cannot collide.
    std::map<std::uint32_t, char> retuneByAddress;
    for (std::size_t i = 0; i < notes.size(); ++i) {
      if (retune[i]) retuneByAddress[notes[i].address] = 1;
    }

    for (const MergeItem& item : timeline) {
      // Advance the build's clock to the item's tick. In a well-formed track this is exact: the notes
      // already carry their own cumulative ticks and the commands sit between them. A command that
      // arrives BEFORE the clock (which a loop can produce) is emitted at the clock rather than moving it
      // backwards, because a sequence cannot travel back in time within one pass.
      build.tick = std::max(build.tick, item.tick);

      // Mark where the loop returns to, using the tick the decoder recorded rather than a re-derivation.
      // The tick is widened rather than the comparison narrowed: a loop tick is a non-negative count of
      // ticks, and `item.tick` is signed only because the model carries -1 for "not a note".
      //
      // AND EMIT THE IN-STREAM LOOP, WHICH WAS THE MISSING HALF. `Track::loops`/`loopPoint`/`loopEnd` are
      // the EDITOR's and this engine's channel; an exported AKAO sequence loops only through a `0xC8
      // LoopStart` .. back-edge pair, and `akao_encode.cpp` writes loop bytes ONLY for events of
      // `Category::Loop`. MEASURED before this (`scratch/ff6/loop_export.exe`, all 77 songs): **61 songs
      // carried loop metadata on at least one track, 458 tracks in total, and 0 of them carried an
      // in-stream Loop event** -- so a PSF exported from any looping FF6 song played once and stopped,
      // while the app looped it correctly from the metadata. That is the user's "some looped sequences are
      // not looping and are not being treated like FF4 and FF7 treat them", and it is the same defect FF5's
      // converter fixed on its side (docs/51 section 11; `akao_snes_v3_convert.cpp` ~1327-1392).
      //
      // FF6's `$F6 Goto` is an unconditional back-edge the driver keeps taking, so the loop is INFINITE and
      // the matching back-edge is FF7's `0xCA LoopAgain` -- no operands, returns to the enclosing `0xC8` for
      // ever. `0xC9 LoopUntil` is the COUNTED close and is not what a `$F6` means; FF6's counted loops are
      // `$E2`/`$E3`, which this converter already represents as the track's loop point rather than as FF7
      // nesting.
      if (hasLoop && !loopMarked && static_cast<std::uint32_t>(std::max(0, item.tick)) >= loopTick) {
        build.pushRaw(0xC8, Category::Loop, "LoopStart", {});
        build.ff7->loops = true;
        loopMarked = true;
        ++loopsEmitted;
      }

      if (item.isNote) {
        const Ff6Note& note = *item.note;
        const bool isTie = (note.cls == Ff6NoteClass::Index12) == kFf6Index12IsTie;
        const bool isRest = (note.cls == Ff6NoteClass::Index13) == kFf6Index12IsTie;
        const Kind kind = isRest ? Kind::Rest : (isTie ? Kind::Tie : Kind::Note);

        // ---- FF6's SLUR AND LEGATO, NOW ACTUALLY EMITTED (Rule S-1) --------------------------------
        //
        // The user's request: "FF6 does support slurring the same way as FF7 supports Slurring ... We need
        // to enable slurring in FF5 and 6 please."
        //
        // WHAT WAS WRONG. The decoder has carried the driver's flag onto every note it covers since the
        // FF6 round -- `Ff6Note::slur` / `Ff6Note::legato`, and docs/50 section 9 counts 9,415 `$E4` sites
        // in 45 of the 77 songs -- but the EMITTER used them for nothing at all. `note.slur` reached one
        // census counter and one tally line, and every slurred note came out as an ordinary note: a fresh
        // attack on every note of every slurred passage.
        //
        // WHY THE TARGET'S `0xCC` IS THE RIGHT COUNTERPART, from the two drivers rather than from the
        // similarity of the names (docs/49 section 8.4, docs/50 section 6):
        //
        //   * FF6's flag re-sets the held latch `$0059` on every note byte, so the key-off at `$034C` is
        //     skipped and the voice is never released; and after the first slurred note has consumed the
        //     one-shot gate `$005D`, the key-on is suppressed as well, so the envelope is not restarted.
        //   * FF7's `0xCC` makes the next note RETUNE the sounding voice instead of re-attacking it, and
        //     `player.cpp` retargets the previous note's own note-off to the end of the slurred note, so
        //     the voice is never released either. Its FIRST note after SlurOn has nothing to bend from and
        //     therefore sounds normally -- FF6's one-shot gate, reached by a different mechanism.
        //
        // THE LENGTH IS NOT TOUCHED, which is the whole of Rule S-1: VGMTrans models FF6's slur as
        // `dur = len` (no two-tick cut) and the driver's own slur path does not read the duration at all,
        // so this emits state and leaves every note's written length alone.
        //
        // THE STATE MACHINE IS DRIVEN BY THE NOTES, NOT BY THE `$E4`/`$E6` COMMANDS, because the flag is
        // the decoder's own reading of the driver: `$E5 SlurOff` and `$E7 LegatoOff` are four-byte `ret`
        // stubs (`$0FD3`) that clear nothing, and only a REST clears the flag (docs/49 section 8.4). So a
        // run ends where the decoder says it ends, and a `$E4` with no note after it emits nothing.
        //
        // EVERY NOTE-CLASS BYTE DECIDES, INCLUDING THE REST THAT ENDS THE RUN. The first version ran this
        // check on `Kind::Note` only, on the reasoning that "a tie or a rest is not a key-on, so the next
        // NOTE decides where the `0xCD` lands". That is what put a rest INSIDE the window: the decoder clears
        // both flags while it processes the rest byte (docs/49 section 8.1, `$04B0`/`$04B3`), so the rest is
        // where the run ends and it is not a slurred event itself -- and the user's words for it were "if a
        // stop happens on a note, it technically needs to stop before that note". Holding the run open across
        // the rest also MERGED two separate figures into one window whenever a `$E4`/`$E6` followed the rest,
        // which is the "strings are over slurring" report: the amber region and its arcs ran over silence and
        // into the next section.
        //
        // A TIE still cannot open or close anything by itself: the tie class does not touch the flags, so a
        // tie carries whatever state is in force and this comparison is a no-op for it.
        {
          // THE STRETCH IS FF7's LEGATO; THE RETUNE RUNS INSIDE IT ARE FF7's SLUR. See the block above the
          // timeline walk for why one opcode cannot say both: an armed note must ATTACK (so it cannot be
          // inside `0xCC`) while its span still has to reach the next note (so it cannot be cut either).
          const auto it = retuneByAddress.find(note.address);
          const bool wantRetune = it != retuneByAddress.end() && it->second != 0;
          const bool uncutFlag = note.slur || note.legato;
          // ---- `0xD0 LegatoOn` IS "UNCUT, ATTACKS KEPT" -- AND IT MUST NOT OVERLAP A SLUR WINDOW -------
          //
          // The user: "it seems legato is being turned on somewhere but never getting shut off before the
          // trumpet plays so the trumpet sounds bad." The hold used to be opened for `note.slur ||
          // note.legato` and left open while either flag was set, so on `303 The Fierce Battle` track 1 --
          // the track that plays the 7thpulse and then, from tick 3312, the trumpet -- FF7's LEGATO state
          // ran from the `$E4` at tick 48 to the end of the track with no `0xD1` before the trumpet.
          //
          // FF6's `$E4` is a SLUR, and the slur is already stated by `0xCC`/`0xCD` around this loop (the
          // retune figures). The hold is the OTHER half of Rule S-1 -- "do not cut the note; the envelope
          // still restarts" -- which an `$E4` figure's ARMED note needs, because it attacks and is still
          // uncut. So the hold is opened only for a flagged note that is NOT inside a slur window, and the
          // two states can no longer overlap (checked by `tests/ff6_slur_windows.cpp`, which is what caught
          // the first version of this fix dropping the hold altogether: the uncut span has to be stated by
          // SOMETHING, or the FF7 encoder's own `if (!slur && !legato) duration -= 2` cuts it on the way
          // back out, and ~1,000 of the corpus's armed notes became "full span with no state").
          if (wantRetune != build.slurEmitted) {
            build.pushRaw(wantRetune ? 0xCC : 0xCD, Category::Control, wantRetune ? "SlurOn" : "SlurOff", {});
            build.slurEmitted = wantRetune;
            if (wantRetune) {
              tally.bump("an FF6 retune run is emitted as FF7 0xCC SlurOn (Rule S-1)");
            }
          }
          const bool holdOn = uncutFlag && !build.slurEmitted;
          if (holdOn != build.legatoEmitted) {
            build.pushRaw(holdOn ? 0xD0 : 0xD1, Category::Control, holdOn ? "LegatoOn" : "LegatoOff", {});
            build.legatoEmitted = holdOn;
            if (holdOn) {
              tally.bump("an FF6 flagged note that ATTACKS is held with 0xD0 (uncut, outside a slur window)");
            }
          }
        }

        int key = note.key;
        // A per-sample transpose moves where the NOTE is named, not how the source sounds.
        if (!options.replaceSoundbank) {
          int program = note.program;
          if (program < 0) program = source.lastProgram;
          if (const auto it = options.instrumentTransposeSemitones.find(program);
              it != options.instrumentTransposeSemitones.end()) {
            key += it->second;
          }
        }
        // THE SPAN IS UNCUT UNDER EITHER STATE -- Rule S-1, and it is the FF6 FLAG's business, not the
        // emitted opcode's: an `$E4` slur and an `$E6` legato both mean the driver's `duration - 2` release
        // cut does not apply, in FF6 and in FF7 alike. So the note's own flags are passed as well as the
        // two emitted states, and splitting the `0xD0` emission above (which is legato-only now) does NOT
        // change one note's duration -- `tests/ff6_slur_windows.cpp` and the note counts per song hold.
        emitNoteLike(build, note.duration, kind, key,
                     note.slur || note.legato || build.slurEmitted, tally);
        continue;
      }

      const Ff6Event& ev = *item.event;
      const std::uint8_t a = ev.raw[0];
      const std::uint8_t b = ev.raw[1];
      switch (ev.opcode) {
        case 0xC4:  // Volume
          // THE TRACK'S VOLUME CELL, AND THE CELL THE FADE BELOW RAMPS. FF6's `$C4` and `$C5` share ONE cell
          // (the driver's per-track volume), exactly as FF5's `$D2`/`$D3` do -- so they must share one FF7
          // cell too, and that is why this is `0xA8 Expression` rather than `0xA3 Volume`: the fade opcode
          // ramps EXPRESSION, so a `$C4` written into the volume cell would leave the fade with nothing to
          // start from. This is what FF5's converter does with the identical pair, and it is what makes
          // `anchorExpression` below anchor at the source's own level instead of at full scale.
          build.expression = static_cast<int>(volumeToFf7(a));
          build.anchoredExpression = true;
          build.pushRaw(0xA8, Category::Control, "Expression",
                        {static_cast<std::uint8_t>(volumeToFf7(a))});
          break;
        case 0xC5:  // VolumeFade: (fadeLength, targetVolume)
          // THE OPERANDS WERE THE WRONG WAY ROUND, AND THAT IS THE USER'S "the volume fade outs ... are
          // being missed". FF7's `0xA9` is `(length, target)` -- that is the order the decoder's table gives
          // it, the order `player.cpp` reads it and the order FF4's and FF5's converters emit it -- and this
          // case emitted `(target, length)`.
          //
          // WHAT IT COST, MEASURED on "118 Gau" (its nylon guitars are the parts that fade, and the user
          // named them): the source's `$C5 (C0, 00)` -- fade to silence over 192 ticks -- became
          // `0xA9 {00, C0}`, which the player reads as length 0 (its own "0 means 256" rule) and target
          // `C0 & 7F` = 64. A fade from the current expression to the value it already held: a NO-OP. Every
          // fade-OUT in every song was inaudible by construction, and the fades that survived were the wrong
          // shape -- `$C5 (C0, 14)` (192 ticks to volume 20) became a 20-tick drop to 64.
          if (options.convertSwellsToExpressionFade) {
            anchorExpression(build, tally);
            build.pushRaw(0xA9, Category::Control, "ExpressionFade",
                          {static_cast<std::uint8_t>(a), volumeToFf7(b)});
          } else {
            tally.bump("$C5 volume fade dropped (convertSwellsToExpressionFade is off)");
          }
          break;
        case 0xC6:  // Pan
          build.pushRaw(0xAA, Category::Control, "Pan", {panToFf7(a)});
          break;
        case 0xC7:  // PanFade: (fadeLength, targetPan)
          // The same swap as `$C5`, corrected the same way. FF7's `0xAB` is `(length, target)`.
          build.pushRaw(0xAB, Category::Control, "PanFade", {static_cast<std::uint8_t>(a), panToFf7(b)});
          break;
        case 0xC8: {  // PitchSlide / Portamento: (length, semitones)
          // ---- THE USER'S REPORT: "The Fierce Battle's pitch slides are broken." ----
          //
          // FF7 HAS THE RAMP COMMAND AND THIS EMITTED A TRANSPOSE INSTEAD. `0xA4 PitchSlide (length, signed
          // semitones)` is in the model's own table (akao_seq.cpp), the player glides to the target over
          // `length` ticks and clears the offset at the next note-on (player.cpp's 0xA4 case), and both the
          // piano roll's note bends and the effect lanes already read it. FF6's `$C8` carries exactly that
          // pair, and the sibling driver's converter has emitted `0xA4` for its own `$D6 PitchSlide` all along
          // (akao_snes_v3_convert.cpp) -- so this is the same command converted the same way, not a new idea.
          //
          // WHAT THE OLD EMISSION DID, measured on `303 The Fierce Battle` (song 44) AFTER the walk fix that
          // made both sites reachable: tracks 0 and 1 each carry `$C8 30 FA` at tick 2496 (six semitones
          // down) and `$C8 30 06` at tick 3264 (six up). Emitted as an immediate `0xC0 Transpose`, the first
          // left both tracks six semitones FLAT for the next 768 ticks and the second then left them six
          // semitones SHARP to the end of the song -- a persistent tritone, which is what the user heard. The
          // user's own reference (`fierce_example_repeat.mid`, and their words "a pitch bend down on the first
          // part, and up on the second") has each gesture RAMP over about half a beat and RESET at the next
          // note: that is what `0xA4` does and what `0xC0` cannot do at all.
          //
          // THE OPERANDS GO OUT RAW, like FF5's. `length` is the written operand; the handler stores
          // `length + 1` as a countdown, so a written 0 is ONE step, not FF7's "0 means 256". `semitones` is
          // the signed byte. WHETHER THE HARDWARE MOVES EXACTLY THAT MANY SEMITONES IS UNRESOLVED (docs/49
          // Q-9: the accumulator's scaling is unread) and NO SCALING FACTOR IS INVENTED HERE -- the same
          // position FF5's `$D6` takes, whose phrase-versus-hardware disagreement is recorded in its converter.
          const int semitones = static_cast<std::int8_t>(b);
          const std::uint8_t length = a == 0 ? 1 : a;
          build.pushRaw(0xA4, Category::Control, "PitchSlide",
                        {length, static_cast<std::uint8_t>(semitones & 0xFF)});
          tally.bump("$C8 portamento emitted as FF7's own 0xA4 PitchSlide ramp (length, signed semitones)");
          break;
        }
        case 0xC9: {  // VibratoOn: (delay, rate, depth)
          // BOTH MODES carry the song's own vibrato through the measured laws. The 2026-10-18
          // arrange experiment (FF7's fixed 96/1/6 + depth 10 for every source) was measured against
          // the cartridge with tests/ff6_lfo_audit.cpp and was wrong twice over: FF6's corpus vibrato
          // is ~9.9 Hz where FF7's rate-1 sine is 6.25 Hz (-37%, the user's "way too slow"), and a
          // fixed 96-tick delay at FF6's slower tick domain lands 2x late (the ending theme: 0.86 s
          // native, 1.71 s arranged - the user's "delay very slow"). The arrangement changes the
          // TIMBRE - the samples - not the song's expression.
          //
          // THE OPERANDS' ROLES ARE THE DRIVER'S, NOT THE ORDER THEY ARRIVE IN: `b` (raw[1]) is the
          // DEPTH the rate law divides by, and `ev.raw[2] & $3F` is the RATE the law advances by. See the
          // role note on `Ff6LfoSetting`; the decoder has already masked the rate.
          const Ff6LfoConversion conv =
              ff6ConvertLfoRateWithDepth(ev.raw[2] & 0x3F, static_cast<int>(b));
          build.pushRaw(0xB4, Category::Control, "Vibrato",
                        {static_cast<std::uint8_t>(ff6ConvertLfoDelay(a, kFf6DelayTickHz)),
                         static_cast<std::uint8_t>(conv.targetRate), 0});
          build.pushRaw(0xB5, Category::Control, "VibratoDepth", {ff6DepthToFf7(b, tally)});
          seq.diagnostics.push_back(
              "vibrato at tick " + std::to_string(ev.tick) + ": FF6 rate " +
              std::to_string(ev.raw[2] & 0x3F) + " (depth operand " + std::to_string(b) + ") = " +
              std::to_string(conv.sourceHz) + " Hz -> FF7 rate " + std::to_string(conv.targetRate) +
              " = " + std::to_string(conv.targetHz) + " Hz, error " +
              std::to_string(static_cast<long long>(conv.errorCents)) + " cents" +
              (conv.clamped ? " (CLAMPED to the target's range)" : ""));
          tally.bump("$C9 vibrato converted through the rate law");
          break;
        }
        case 0xCA:  // VibratoOff
          build.pushRaw(0xB6, Category::Control, "VibratoOff", {});
          break;
        case 0xCB: {  // TremoloOn: raw order (delay, depth, rate) - the same roles as $C9
          // BOTH MODES convert, like the vibrato above. `b` (raw[1]) is the DEPTH; raw[2] is the
          // RATE. The old arrange path converted the rate operand as a depth.
          const Ff6LfoConversion conv =
              ff6ConvertLfoRateWithDepth(ev.raw[2] & 0x3F, static_cast<int>(b));
          build.pushRaw(0xB8, Category::Control, "Tremolo",
                        {static_cast<std::uint8_t>(ff6ConvertLfoDelay(a, kFf6DelayTickHz)),
                         static_cast<std::uint8_t>(conv.targetRate), 0});
          build.pushRaw(0xB9, Category::Control, "TremoloDepth", {ff6DepthToFf7(b, tally)});
          if (conv.clamped) tally.bump("a tremolo rate clamped to the target's range");
          break;
        }
        case 0xCC:  // TremoloOff
          build.pushRaw(0xBA, Category::Control, "TremoloOff", {});
          break;
        case 0xCD:  // PanSlide: (speed, targetPan) - a slide, NOT an LFO (docs/50 section 4)
          // DROPPED, BECAUSE THE NEAREST OPCODE IS A DIFFERENT COMMAND. This used to emit 0xBB as
          // "PanSlide" with three operands; 0xBB is AdsrSustainMode with ONE, so the two extra bytes were
          // read as the next event and the stream desynced from that point on. FF7's nearest real commands
          // are 0xBC PanLfo(2) and 0xAB PanFade(2), and NEITHER is a slide: a slide travels once to a
          // value, an LFO oscillates, and a fade arrives over a length. Substituting one of those would
          // invent a gesture the cartridge did not ask for, so the slide is dropped and COUNTED, the way
          // every other loss in this converter is.
          tally.bump("$CD pan slide dropped: FF7's nearest commands are an LFO and a fade, neither of which "
                     "is a one-way slide");
          break;
        case 0xCE:  // PanSlideOff
          tally.bump("$CE pan slide off dropped: FF7 has no matching command");
          break;
        case 0xCF:  // NoiseFreq
          tally.bump("$CF noise frequency dropped: FF6's noise generator has no FF7 equivalent");
          break;
        case 0xD0:  // NoiseOn
          tally.bump("$D0 noise on dropped: FF6's noise generator has no FF7 equivalent");
          break;
        case 0xD1:  // NoiseOff
          tally.bump("$D1 noise off dropped: the corresponding noise was dropped too");
          break;
        case 0xD2:  // PitchModOn
          build.pushRaw(0xC6, Category::Control, "PitchModOn", {});
          break;
        case 0xD3:  // PitchModOff
          build.pushRaw(0xC7, Category::Control, "PitchModOff", {});
          break;
        case 0xD4:  // EchoOn - per VOICE in FF6, global in FF7 (Rule E-1)
          build.echoed = true;
          build.pushRaw(0xC2, Category::Control, "ReverbOn", {});
          break;
        case 0xD5:  // EchoOff
          build.echoed = false;
          build.pushRaw(0xC3, Category::Control, "ReverbOff", {});
          break;
        case 0xD6:  // Octave, ABSOLUTE
          ensureOctave(build, a);
          break;
        case 0xD7:  // OctaveUp
          ensureOctave(build, build.octave + 1);
          break;
        case 0xD8:  // OctaveDown
          ensureOctave(build, build.octave - 1);
          break;
        case 0xD9:  // TransposeAbs
          build.pushRaw(0xC0, Category::Control, "Transpose", {a});
          break;
        case 0xDA:  // TransposeRel
          build.pushRaw(0xC1, Category::Control, "TransposeRel", {a});
          break;
        case 0xDB: {  // Tuning: an absolute 16-bit addend on the sounding pitch register
          // THE SCALE IS ESTABLISHED NOW, FROM THE DRIVER'S OWN ARITHMETIC, and the two earlier wrong
          // readings are recorded below so they are not tried again.
          //
          // THE HANDLER is ARAM $174E and it is four bytes: `d5 60 f7` (`mov $F760+x,a`) then `6f` (`ret`).
          // ONE operand byte, written as the LOW byte of a 16-bit cell. Its high byte (`$F761`) is zeroed at
          // voice/SFX init (ARAM $0B2F) and by `$D3 PitchModOff` (ARAM $14F2), and nothing on the music path
          // increments it -- so the addend is simply the operand, and the command is ABSOLUTE, not
          // accumulating. That is the fact the earlier `asl a,#6` reading got wrong: there is no shift, and
          // the two bytes after the handler are the NEXT handler.
          //
          // THE CONSUMER is the pitch routine at ARAM $0554, and it is a carry-aware 16-bit add into the
          // register the pitch table produced:
          //     $0569  f5 40 f7   mov a !$f740+x
          //     $056C  60         clrc
          //     $056D  95 60 f7   adc a !$f760+x     <- the operand's LOW byte
          //     $0570  0d 2d      push psw / push a  <- carry preserved
          //     $057E  f5 41 f7   mov a !$f741+x     <- the HIGH byte, added with that carry
          //
          // SO THE UNIT IS A FRACTION OF THE PITCH REGISTER, NOT A SEMITONE LADDER: `$DB n` adds `n/65536`
          // of the register, and the interval it produces therefore DEPENDS ON THE NOTE,
          //     cents = 1200 * log2(1 + n/(65536 * k)),   k = the note's pitch-table entry / 4096,
          // which at the table's unity entry (4096, i.e. B at octave 4) is `1200*log2(1 + n/65536)`:
          // **0.293 cents per unit, 0.0029 semitones per unit**. MEASURED over the corpus
          // (`scratch/ff6/db_tuning.exe`): 15 commands in 8 songs, and FOUR distinct operands --
          // `1 x2, 2 x9, 4 x1, 254 x3` -- i.e. +0.03, +0.05, +0.11 and +6.70 cents. FF6's tuning is a
          // FINE tune: the largest addend any of the 77 songs asks for is a fourteenth of a semitone.
          //
          // WHAT THE SECOND WRONG READING WAS, recorded: the pitch table at ROM 0x051C9F is a 100-cent
          // SEMITONE ladder (+99.8 cents at its top) and says nothing about this command, because the
          // command never reads it -- it adds to the register the table produced.
          //
          // THE TARGET. FF7's `0xD8 Tuning` is a signed byte in SIXTEENTHS OF A SEMITONE -- `player.cpp`
          // divides it by 16 to get semitones and `akao_seq.cpp`'s table gives it one operand -- so one FF7
          // unit is 6.25 cents. The conversion is therefore `units = round(cents / 6.25)` with the
          // quantisation error counted, exactly the way every other loss in this converter is counted.
          //
          // WHAT IS LOST, and it is the one thing the target cannot express: FF7's value is a FLAT interval
          // while FF6's is register-proportional, so a `$DB` that is exact at one note is up to a factor of
          // two out at another (the corpus's deepest note would get 13.4 cents where its top note gets 3.4).
          // The error is bounded by the operand's own size, which is why it is stated rather than modelled.
          const double cents = ff6TuningCentsAtUnity(a);
          const long units = std::lround(cents / kFf7TuningCentsPerUnit);
          const long clamped = std::clamp<long>(units, -128, 127);
          if (clamped != units) tally.bump("$DB tuning clamped to the target's signed-byte range");
          if (clamped != 0) {
            build.pushRaw(0xD8, Category::Control, "Tuning",
                          {static_cast<std::uint8_t>(static_cast<std::int8_t>(clamped))});
          }
          tally.bump(cents == 0.0
                         ? "$DB tuning: the operand asks for no pitch change and no event is emitted"
                         : "$DB tuning converted from the driver's own register addend (0.293 cents/unit at "
                           "unity) into FF7's 1/16-semitone scale, error counted");
          break;
        }
        case 0xDC: {  // ProgramChange - the operand IS the sample number
          int program = a;
          if (options.replaceSoundbank) {
            // REPLACE SOUNDBANK: The FF6 bank's programMap maps FF6 sample numbers (slots) directly to
            // articulations. Keeping the operand as the FF6 sample number (a) ensures the FF6 bank
            // addresses the correct sample.
            program = a;
            tally.bump("REPLACE SOUNDBANK: the FF6 sample number was kept as the program");
          } else if (options.arrange && options.arrangeProgram >= 0) {
            // ARRANGE: map the whole song onto ONE FF7 program, which is what "re-maps the entire song
            // to FF7's samples ... as if you were listening to the song in FF7 itself" asks for when the
            // caller has chosen a target.
            program = options.arrangeProgram;
            tally.bump("ARRANGE: sample replaced by the chosen FF7 program");
          } else if (const auto it = options.instrumentMapping.find(a);
                     it != options.instrumentMapping.end()) {
            program = it->second;
          } else {
            // FF6 writes the operand STRAIGHT INTO SRCN, so leaving it alone gives a program number
            // whose meaning is the FF6 sample. That is honest only if the caller knows, so it is counted.
            tally.bump("program change with no mapping entry: the FF6 sample number was kept as the "
                       "program");
          }
          build.pushRaw(0xA1, Category::Control, "ProgramChange",
                        {static_cast<std::uint8_t>(program & 0x7F)});
          // ---- AND THE CARTRIDGE'S OWN ENVELOPE FOR THIS SLOT ---------------------------------------
          //
          // THE DEFECT THIS FIXES, in the user's words: "some of the FF6 sample ADSRs are converting, and
          // some are not. Example is Kefka's theme, the pizz sample should be using an SNES SR of 15".
          // Exactly right, and the split is between the two envelope paths:
          //
          //   * the SEQUENCE's own `$DD`/`$DE`/`$DF`/`$E0` commands carry one field in the operand and were
          //     already converted (below) -- but only 36 of the 77 songs issue any of them;
          //   * the SAMPLE SLOT's envelope -- what the driver writes into $F900/$F901 from `$1A80 + 2*program`
          //     when the note starts -- was never read, so every other program, and every note of a song
          //     that issues no ADSR command, took the loaded bank's envelope instead of the cartridge's.
          //
          // Kefka's pizz is program 32 and its slot envelope is $FF/$F5: AR 15, DR 7, SL 7, sustain rate
          // $15 -- the "SR 15" the user read off the cartridge, and the snapshot's own live voice 0 holds
          // exactly that pair. 41 of the 77 songs never issue an ADSR command at all.
          //
          // THE TABLE IS ORACLE DATA, for the same reason the slot map above it is: those twenty bytes are
          // runtime state (measured: not in the ROM verbatim, not with a 2..8-byte stride, and not as an SR
          // list -- 0 hits each across three songs). See `ff6_slot_map_generated.h`, whose generator also
          // cross-checks the table against the live registers of every snapshot.
          //
          // CONVERTED THROUGH docs/46's TABLES, the same ones the explicit commands use: AR and SR by table
          // lookup, DR by table lookup, and SL by the exact identity `PS1_SL = SNES_SL * 2 + 1` (section
          // 5.2), which is why a full-sustain slot ($E0/$E5 and up) lands on 15. The commands below then
          // override individual fields at their own ticks, which is the cartridge's own order: the slot
          // envelope is written at note start, and a `$DF`/`$E0` later in the stream changes it.
          if (options.songOrdinal >= 0) {
            std::uint8_t adsr1 = 0;
            std::uint8_t adsr2 = 0;
            if (ff6SlotAdsrFor(options.songOrdinal, a, &adsr1, &adsr2)) {
              const std::uint8_t sustainLevel = static_cast<std::uint8_t>(((adsr2 >> 5) & 0x07) * 2 + 1);
              build.pushRaw(0xAD, Category::Control, "AdsrAttackRate",
                            {kFf5AttackRateToFf7[adsr1 & 0x0F]});
              build.pushRaw(0xAE, Category::Control, "AdsrDecayRate",
                            {kFf5DecayRateToFf7[(adsr1 >> 4) & 0x07]});
              build.pushRaw(0xAF, Category::Control, "AdsrSustainLevel", {sustainLevel});
              build.pushRaw(0xB1, Category::Control, "AdsrSustainRate",
                            {kFf5SustainRateToFf7[adsr2 & 0x1F]});
              // AND THE RELEASE, which FF6 has no way to specify and we were therefore never emitting.
              //
              // THE GAP THIS CLOSES, recorded in docs/53 and named by the user: "the crash ADSR ... is not
              // playing still". On the S-DSP the release in ADSR mode is NOT programmable -- key-off runs the
              // hardware's own exponential fall, 8.00 ms -- so the cartridge has ONE release for every voice of
              // every song, and docs/46 section 5.5 measures its PS1 equivalent as release rate 6
              // (`kFf5ReleaseRateFf7`, exponential, 7.94 ms). Without this event an imported crash kept the
              // loaded bank's release instead, which is nobody's release: too long and the cymbal rings past
              // its sample, too short and its tail is chopped. FF7 is different and this must not be applied
              // to it -- FF7's own songs carry a per-instrument `0xB2` and the player honours it.
              build.pushRaw(0xB2, Category::Control, "AdsrReleaseRate",
                            {kFf5ReleaseRateFf7});
              // ---- AND THE THREE MODE FIELDS, WITHOUT WHICH THE RATES ABOVE MEAN NOTHING ---------------
              //
              // THE USER'S SECOND REPORT IS WHAT FOUND THIS: "there's still no working ADSR that I can hear
              // ... the crash doesn't ring out, the pizz's are also playing flat". A RATE alone does not say
              // which way a phase moves or whether it is exponential: the PS1 register carries those in its
              // mode bits, and FF7 writes them with `0xB7` (attack), `0xBB` (sustain) and `0xBF` (release) --
              // `player.cpp`'s ADSR cue handler puts them in fields 5, 6 and 7. So our AR/DR/SL/SR values were
              // landing on WHATEVER DIRECTION the loaded envelope already had, which is why a pizz sustained
              // flat forever and a crash did not decay: the rates were right and the shape was not.
              //
              // THE SNES SHAPE, from docs/46 sections 2.6 and 2.7: the sustain phase is an EXPONENTIAL DECAY
              // (SR 0 is the only hold, and every other SR value decays), and the release is exponential as
              // well. Its attack is a linear rise. In the player's field encoding that is
              //   attack  = 0  (linear, increasing)
              //   sustain = 4 | 2  (exponential | decreasing)
              //   release = 4      (exponential)
              // -- `adsrFromFields` reads bit 2 of each mode as "exponential" and bit 1 of the sustain mode as
              // "decreasing", which is exactly this encoding. The S-DSP has no such bits of its own, so there
              // is no operand to convert: the shape is a property of the hardware being emulated.
              build.pushRaw(0xB7, Category::Control, "AdsrAttackMode", {0});
              build.pushRaw(0xBB, Category::Control, "AdsrSustainMode", {6});
              build.pushRaw(0xBF, Category::Control, "AdsrReleaseMode", {4});
              ++adsrSlotEvents;
              tally.bump("$DC: the cartridge's own slot envelope was emitted as 0xAD/0xAE/0xAF/0xB1 "
                         "through the docs/46 tables");
            } else {
              tally.bump("$DC: this slot holds no envelope in the snapshot's table (unused slot), so the "
                         "bank's own envelope stands");
            }
          }
          break;
        }
        // ---- FF6'S EXPLICIT ADSR COMMANDS, CONVERTED THROUGH THE SAME TABLES FF5 USES ----------------
        //
        // THE DEFECT THIS FIXES, measured: these four were dropped as ONE class with the reason "the
        // per-program table is runtime-built". That reason is true of `$E1` ONLY -- and the corpus never
        // issues `$E1` (**0 sites**). The four explicit commands carry their envelope field IN THE OPERAND
        // and the corpus issues **739 of them across 36 of the 77 songs**:
        //
        //     $DD AdsrAR  304 sites / 36 songs   -> never dropped again
        //     $DE AdsrDR    0 sites /  0 songs
        //     $DF           4 sites /  3 songs
        //     $E0           431 sites / 36 songs
        //     $E1 default   0 sites /  0 songs   -> still dropped, and NOW with an accurate reason
        //
        // THE MASKS ARE THE DRIVER'S, READ FROM THE HANDLER BYTES (ARAM == ROM + 0x050510, verified equal for
        // all four), AND THEY CORRECT docs/49's OPERAND TABLE. The handlers write the S-DSP register fields:
        //
        //     $DD @ $1538:  28 0f / c4 a2 / ... / 28 70 / 04 a2 / 08 80 / d5 00 f9
        //                   -> `and a,#$0f` then OR into ADSR1 ($F900) bits 3-0   = ATTACK RATE
        //     $DE @ $1568:  28 07 / 9f / c4 a2 / ... / 28 0f / 04 a2 / 08 80 / d5 00 f9
        //                   -> `and a,#$07`, `xcn` (swap nibbles) -> ADSR1 bits 6-4  = DECAY RATE
        //     $E0 @ $158d:  28 1f / c4 a2 / f5 01 f9 / 28 e0 / 04 a2 / d5 01 f9
        //                   -> `and a,#$1f`, then OR into ADSR2 ($F901) through `$e0` = bits 7-5
        //                                                                          = SUSTAIN LEVEL
        //     $DF @ $157b:  28 07 / 9f / 1c / c4 a2 / f5 01 f9 / 28 1f / 04 a2 / d5 01 f9
        //                   -> `and a,#$07`, `xcn`, `asl` -> ADSR2 bits 4-0         = SUSTAIN RATE
        //
        // So **docs/49's table has `$DF` and `$E0` SWAPPED AGAINST ITS OWN LABELS**, and so did this converter
        // until the cartridge settled which way round they go: **`$E0` is the sustain RATE (5 bits, 0..31) and
        // `$DF` the sustain LEVEL (3 bits, 0..7)**, which is what the hardware field widths say and what the
        // user measured on the SNES. See the block on the two cases below for the evidence; the earlier
        // reading here -- "`$E0` masks FIVE bits into the 7-5 field" -- is the one that was wrong, and it put
        // SL 1 on a cello that should hold at 15.
        //
        // THE CONVERSION IS FF5'S, through `docs/46`'s tables, because the SNES field domains are identical:
        // AR/DECAY/SUSTAIN-RATE/SUSTAIN-LEVEL are 4/3/5/3-bit in both games and sit at the same register
        // positions, so FF7's `0xAD`/`0xAE`/`0xAF`/`0xB1` are the same fields.
        //
        // **NO MERGE IS NEEDED HERE, AND THAT IS A DIFFERENCE FROM FF5'S CASE.** FF5 merges `$EC`+`$ED` into
        // FF7's two-operand `0xB0 AdsrDecaySustain` (width 2) because that is the shape its builder chose.
        // FF7 ALSO has the SEPARATE one-operand forms -- the project's own table gives `0xAE AdsrDecayRate`
        // (1) and `0xAF AdsrSustainLevel` (1), and `player.cpp`'s `CueKind::Adsr` applies each to its own
        // envelope field (`0xAE` -> fields[1], `0xAF` -> fields[2], `0xB0` -> both). So each FF6 command maps
        // to its own one-operand target and nothing has to be carried between commands. That is verified
        // against the table's widths, not assumed: `0xB0` is the only width-2 form of the four.
        case 0xDD:  // AdsrAR -> 0xAD AdsrAttackRate, 4-bit source field
          build.pushRaw(0xAD, Category::Control, "AdsrAttackRate",
                        {kFf5AttackRateToFf7[a & 0x0F]});
          ++adsrEventsEmitted;
          tally.bump("$DD attack rate emitted as FF7 0xAD through the docs/46 table");
          break;
        case 0xDE:  // AdsrDR -> 0xAE AdsrDecayRate (ONE operand, so no merge is needed)
          build.pushRaw(0xAE, Category::Control, "AdsrDecayRate",
                        {kFf5DecayRateToFf7[a & 0x07]});
          ++adsrEventsEmitted;
          tally.bump("$DE decay rate emitted as FF7 0xAE through the docs/46 table");
          break;
        // ---- `$E0` IS THE SUSTAIN **RATE** AND `$DF` IS THE SUSTAIN **LEVEL** ------------------------
        //
        // THE USER FOUND THIS BY READING THE REGISTERS, and it is the difference between a cello that sings
        // and one that fades to nothing: "On the playstation hardware, I see AR 00 DR 09 SL 01 SR 75 RR 06.
        // On SNES I see: A F D 7 S 7 SR 08 ... I believe that's the issue, we have a decay and sustain when
        // there shouldn't be one."
        //
        // `118 Gau`'s cello track (program 32) writes `$E0 8` at tick 0. THE CARTRIDGE KEEPS SL 7 (full) AND
        // TAKES SR 8 FROM THAT OPERAND -- the user's own SNES reading -- so `$E0` carries the sustain RATE.
        // That also matches the hardware fields, which are what docs/46 measures: SNES SL is THREE bits
        // (0..7) and SNES SR is FIVE (0..31). The previous round had them the other way round, having read
        // the driver's byte code as `$E0` masking five bits into the level; the widths decided it, and the
        // consequence was severe: `(8 & 0x1F) * 2 + 1` = 17 for a 4-bit PS1 field, which truncates to
        // SL = 1 -- a note that decays to a sixteenth of its level, which is exactly the quiet cello.
        case 0xE0:  // AdsrSR -> 0xB1 AdsrSustainRate (FIVE-bit source field, the SNES SR domain 0..31)
          build.pushRaw(0xB1, Category::Control, "AdsrSustainRate",
                        {kFf5SustainRateToFf7[a & 0x1F]});
          ++adsrEventsEmitted;
          tally.bump("$E0 sustain RATE emitted as FF7 0xB1 through the docs/46 table");
          break;
        case 0xDF:  // AdsrSL -> 0xAF AdsrSustainLevel (THREE-bit source field, the SNES SL domain 0..7)
          build.pushRaw(0xAF, Category::Control, "AdsrSustainLevel",
                        {static_cast<std::uint8_t>((a & 0x07) * 2 + 1)});
          ++adsrEventsEmitted;
          tally.bump("$DF sustain LEVEL emitted as FF7 0xAF through the docs/46 table");
          break;
        case 0xE1:
          // THE ONLY ONE THAT REALLY IS UNCONVERTIBLE, and the corpus never issues it (0 sites in 77
          // songs). `$E1` reloads from the runtime `$1A80` table, which is per-song and not in the image
          // (docs/49 section 14.5n), so there is no operand to convert. Rule A-1 still holds: no GAIN
          // envelope is emitted for FF6 in any path.
          tally.bump("$E1 ADSR default reload: the table it reads is runtime-built and not in the image, "
                     "and the corpus issues this command 0 times");
          break;
          break;
        case 0xE2:  // LoopStart - the sequence's own loop, which the layout below marks
          tally.bump("$E2 loop start: represented as the track's loop point rather than as an FF7 0xC8, "
                     "because AKAO's LoopStart opens a BODY and the loop here is the song's");
          break;
        case 0xE3:  // LoopEnd
          tally.bump("$E3 loop end: the loop is the track's, marked on the layout rather than closed");
          break;
        case 0xE4:  // SlurOn - Rule S-1: a key-on/off suppression, not a note length
          // THE COMMAND IS NOT EMITTED HERE; THE RUN IS. The decoder stamps `Ff6Note::slur` onto every note
          // the flag covers, and the note path above turns that flag into the `0xCC`/`0xCD` pair -- so the
          // state lands on the notes the driver actually held rather than at this byte's tick, which
          // matters when a `$E4` sits between a note and its tie. The tally line that used to stand here
          // said the notation layer "already models" the suppression, which was true of the MODEL and
          // false of this converter: it emitted nothing at all.
          break;
        case 0xE5:  // SlurOff - a `ret` stub (Rule S-2)
          break;
        case 0xE6:  // LegatoOn - the same treatment as the slur (Rule S-1: both gate the key-on)
          break;
        case 0xE7:  // LegatoOff - the same stub
          break;
        case 0xE8:  // OnetimeDuration
          tally.bump("$E8 one-time duration dropped: it overrides the next note's length in FF6's "
                     "driver, and the notes here carry their own lengths");
          break;
        case 0xE9: case 0xEA:
          tally.bump("an SFX jump: no song in the 77-song census uses one");
          break;
        case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF:
        case 0xFD: case 0xFE: case 0xFF:
          // A terminator. The walk has already stopped, so reaching here means the terminator sat between
          // two notes; FF7 has no in-stream end, so it is dropped and counted.
          tally.bump("an in-stream end opcode dropped: FF7 has no equivalent");
          break;
        case 0xF0: {  // Tempo - EVERY site becomes its own 0xE8 at its own tick (R-7)
          // THE 312 DROPPED TEMPO CHANGES, FIXED. This used to skip a `$F0` at tick 0 and DROP every later
          // one, on the belief that AKAO holds a single tempo per song. FF7's `0xE8` is an in-stream
          // command, and FF5's converter emits 211 of them over 67 songs, so the belief was wrong for the
          // target as well as for the source. MEASURED: 390 `$F0` sites, 77 emitted, 312 dropped.
          //
          // The tempo goes through the SAME physical law as the head tempo (`ff6BpmForTempoOperand` ->
          // `ff6PeriodForTempoOperand`, VGMTrans' SNES law and the exact inverse of the target's own), so a
          // mid-song change lands on the period the source asks for rather than on a re-scaled one.
          const int operand = a;
          if (operand > 0) {
            const std::uint16_t period = ff6PeriodForTempoOperand(operand);
            build.pushRaw(0xE8, Category::Tempo, "Tempo",
                          {static_cast<std::uint8_t>(period & 0xFF),
                           static_cast<std::uint8_t>(period >> 8)});
            ++tempoEventsEmitted;
            tally.bump("a $F0 tempo is emitted as an in-stream 0xE8 at its own tick");
          } else {
            tally.bump("a $F0 with operand 0 cannot be expressed as a period and is dropped");
          }
          break;
        }
        case 0xF1: {  // TempoFade: (fadeLength, newTempo) -- a TEMPO RAMP, and FF7 HAS an opcode for it
          // THE DROP HERE WAS ONE-LINE AND WRONG, and the sibling converter is the proof: FF5's `$F4` is
          // emitted as FF7's `0xE9 TempoFade(length, periodLo, periodHi)` by `akao_snes_v3_convert.cpp`, so
          // the target expresses a tempo ramp and "this model carries one tempo" was never the reason.
          //
          // THE HANDLER, read from the driver image at ARAM $11B8 (byte-identical to ROM 0x0516C8):
          //     11B8  c4 49      mov dp,a $49      ; OPERAND 1 -> dp $49, the fade LENGTH
          //     11BA  c4 8c      mov dp,a $8c      ; (stashed first: the fetch below clobbers A)
          //     11BC  3f c9 05   call $05C9        ; fetch OPERAND 2, the NEW TEMPO
          //     11BF  eb 8c      mov y,$8c
          //     11C1  f0 ec      beq $11AF         ; length 0 -> the PLAIN tempo path instead
          //     11C3  80         setc
          //     11C4  a4 46      sbc a $46         ; A = newTempo - CURRENT tempo ($46)
          //     11C6  f0 ed      beq $11B5         ; EQUAL -> no fade at all
          //     11C8  3f c5 0c   call $0CC5        ; the shared step calculator
          //     11CD  da 4a      movw dp,ya $4a    ; the fade STEP lands at dp $4A
          //
          // So the operands are `(length in ticks, target tempo)` and the target tempo is the SAME quantity
          // `$F0` carries -- the driver compares the two directly -- so it goes through the same physical law
          // and the same `ff6PeriodForTempoOperand` conversion the plain tempo uses. The length is a tick
          // count and is passed through, exactly as FF5's case does (`{a, periodLo, periodHi}`).
          //
          // MEASURED over the corpus (`scratch/ff6/f1_f4_sites.cpp`): **12 sites in 8 songs, lengths 96/144/
          // 192/216 and NONE with length 0**, so every site is a real ramp and none needs the driver's
          // plain-tempo branch. The target tempos convert to periods 4307..17227 (20.03..80.13 BPM), all
          // inside FF7's 16-bit period range.
          // The driver's "newTempo == current tempo -> no fade" branch cannot be evaluated here (the current
          // tempo is runtime state that a converter walking the stream does not carry), so it is not
          // reproduced; a site where the two happened to be equal would emit a fade to the tempo already in
          // force, which is a no-op the target performs harmlessly.
          const int fadeLength = a;
          const int newTempo = b;
          if (newTempo > 0) {
            const std::uint16_t period = ff6PeriodForTempoOperand(newTempo);
            build.pushRaw(0xE9, Category::Tempo, "TempoFade",
                          {static_cast<std::uint8_t>(fadeLength),
                           static_cast<std::uint8_t>(period & 0xFF),
                           static_cast<std::uint8_t>(period >> 8)});
            ++tempoFadeEventsEmitted;
            tally.bump("a $F1 tempo fade is emitted as FF7 0xE9 TempoFade(length, period), the same law "
                       "the plain tempo uses");
          } else {
            tally.bump("a $F1 with new tempo 0 has no expressible period and is dropped");
          }
          break;
        }
        case 0xF2: {  // EchoVolume: FF6's EVOL 0..127 scaled ONTO the player's full-wet range, as FF4's
                      // $D4 does. The old `{a >> 1, 0}` peaked at 63 of 10240 = 0.6% wet, which is why the
                      // reverb flag was on and nothing was heard.
          const unsigned depth = static_cast<unsigned>(a) * chip::kPsxReverbDepthFullWet / 127u;
          build.pushRaw(0xEA, Category::Control, "ReverbDepth",
                        {static_cast<std::uint8_t>(depth & 0xFF),
                         static_cast<std::uint8_t>((depth >> 8) & 0xFF)});
          break;
        }
        case 0xF3:  // PanFade (the second one)
          // `(length, target)`, the same order as `$C7` and the same order FF7's `0xAB` reads. This site had
          // the operands swapped too.
          build.pushRaw(0xAB, Category::Control, "PanFade", {static_cast<std::uint8_t>(a), panToFf7(b)});
          break;
        case 0xF4:  // MasterVolume: ONE operand to a CHIP-GLOBAL cell, so FF7's 0xA3 Volume is its neighbour
          // THE OLD REASON WAS WRONG. It said "FF7's master volume is not a sequence command" -- but
          // `0xA3 Volume` IS a sequence command and FF5's converter maps its own chip-global volume to it:
          // `akao_snes_v3_convert.cpp`'s `case 0xF8: build.pushRaw(0xA3, ..., {a >> 1})`. Bit-for-bit the
          // same shape as FF6's case in the driver image:
          //     ARAM $11D0  c4 51   mov dp,a $51     ; ONE operand to dp $51
          //                6f      ret
          // -- no voice indexing, no per-track state, so it is a chip-global master volume, which is the
          // concept `0xA3` carries.
          //
          // THE HALVING IS FF5'S, AND IT IS STATED RATHER THAN SILENT. `a >> 1` is what the sibling
          // converter does to put a 0..255 AKAO volume onto the target's 0..127 operand; FF6's own handler
          // does NOT halve (it stores the operand verbatim), so the halving here is the TARGET's scale, not
          // the source's arithmetic. It is the same conversion FF5's `$F8` has shipped with, which is why it
          // is used rather than invented -- but a reader should know it came from the sibling, not the driver.
          //
          // MEASURED over the corpus (`scratch/ff6/f1_f4_sites.cpp`): **38 sites in 38 songs**, each at tick
          // 0 with operands 174..248, i.e. every song sets its master volume once at the head and none sets 0.
          build.pushRaw(0xA3, Category::Control, "Volume", {static_cast<std::uint8_t>(a >> 1)});
          tally.bump("a $F4 master volume is emitted as 0xA3 Volume with FF5's /2 target scaling, because "
                     "the handler writes a chip-global cell and 0xA3 is a sequence command");
          break;
        case 0xF5:  // LoopBreak - a volta, which is SEQUENCE-driven and therefore representable in
                    // principle. Counted here because this round does not model it; the loop the song
                    // takes is the one the layout marks.
          tally.bump("$F5 loop break: a volta the FF7 model has no counterpart for (docs/51)");
          break;
        case 0xF6:  // Goto - the loop the layout marks
          tally.bump("$F6 goto: represented as the track's loop point");
          break;
        case 0xF7:  // EchoFeedbackFade
          tally.bump("$F7 echo feedback fade dropped: FF7 has no reverb feedback fade");
          break;
        case 0xF8:  // EchoFirFade
          // Rule E-2, NOT implemented blindly: the FIR preset table's address is still unfound
          // (docs/50 section 14 item 4), so FF6's filter indices cannot be named and mapping them onto an
          // FF7 reverb type would be a guess. Counted rather than guessed.
          tally.bump("$F8 echo FIR fade dropped: FF6's filter indices cannot yet be named, so mapping "
                     "them onto an FF7 reverb type would be a guess (Rule E-2)");
          break;
        case 0xF9:  // IncCpuSharedCounter
        case 0xFA:  // ZeroCpuSharedCounter
          tally.bump("a CPU-shared counter command: it exists so the GAME can change how a track loops "
                     "(docs/51), and nothing in the sequence can resolve it");
          break;
        case 0xFB:  // IgnoreMasterVolume
          tally.bump("$FB ignore master volume dropped");
          break;
        case 0xFC:  // CpuControlledJump - the walk already stopped here
          tally.bump("stopped at an $FC whose destination the game CPU writes: this track's music after "
                     "that point is NOT in the sequence");
          break;
        default:
          tally.bump("an unmapped command");
          break;
      }
    }

    // A RUN THAT REACHES THE END OF THE TRACK IS CLOSED, so the emitted state never dangles. This costs
    // one byte and buys a sequence a reader can walk without carrying slur state into the next track —
    // the same reason every other opened construct here is closed explicitly.
    if (build.slurEmitted) {
      build.pushRaw(0xCD, Category::Control, "SlurOff", {});
      build.slurEmitted = false;
      tally.bump("a slur still in force at the end of a track is closed with 0xCD SlurOff");
    }
    if (build.legatoEmitted) {
      build.pushRaw(0xD1, Category::Control, "LegatoOff", {});
      build.legatoEmitted = false;
      tally.bump("a hold still in force at the end of a track is closed with 0xD1 LegatoOff");
    }

    // A track that never issued an octave still needs one before its first note, and a track with no
    // notes at all needs none. `ensureOctave` is called by the notes themselves, so this only covers the
    // case where a track HAS notes but the walk never saw an octave command - which cannot happen with
    // this decoder, and is asserted rather than assumed.
    //
    // A LOOPING TRACK IS CLOSED WITH THE BACK-EDGE, NOT WITH NOTHING. FF6's `$F6 Goto` keeps returning, so
    // the converted track ends at `0xCA LoopAgain` (which `akao_seq.cpp` implements as a return to the
    // enclosing `0xC8` for ever) instead of simply stopping. A track whose walk stopped at an `$FC` is NOT
    // looping and gets no back-edge -- its music after the gate is genuinely not in the sequence.
    if (loopMarked) {
      build.pushRaw(0xCA, Category::Loop, "LoopAgain", {});
      tally.bump("a looped FF6 track is emitted with 0xC8 LoopStart / 0xCA LoopAgain, so an EXPORTED file "
                 "loops and not only the editor");
    } else if (!build.ff7->events.empty() && build.ff7->events.back().opcode != 0xA0) {
      // ---- A NON-LOOPING TRACK NEEDS ITS OWN TERMINATOR, OR THE READER WALKS OUT OF IT ----------------
      //
      // THE DEFECT THIS FIXES (docs/49 §14.5t). Every FF6 track that does not end in a back-edge used to
      // end on a note or rest byte, and the reader has NO terminator to stop at: `akao_seq.cpp`'s walk
      // only ends at byte `0xA0 End` (line 489) or when it revisits an address. So the walk ran off the
      // end of the track, through the NEXT track's stream, and out of the sequence:
      //
      //     TrackOutOfRange: track 1 ran past the sequence end at 331
      //
      // MEASURED: **17 of the 77 FF6 songs** exported to a file no reader could walk, and the failing
      // tracks' tails were all the same shape -- `... 0x8F 0x39 0x38 0x86`, no transfer -- while every
      // track of a PASSING song ended `0xC8 LoopStart / 0xCA LoopAgain`. `layoutImageLessSequence`
      // already appends exactly this `0xA0` for the image-less NES path (akao_encode.cpp:782-801), so
      // this is the FF6 builder doing what that path does for the reason that path records.
      //
      // THE BYTE, NOT A BACK-EDGE. `0xCA LoopAgain` would be a lie for a track that does not loop, and
      // `0xC8/0xCA` needs a matching pair. `0xA0 End` is the format's own "this track stops here", the
      // reader's documented terminator, and it is what the NES layout already emits.
      build.pushRaw(0xA0, Category::End, "End", {});
      tally.bump("a non-looping FF6 track is closed with 0xA0 End, so the exported file's walk stops at "
                 "the track instead of running out of the sequence (R-8)");
    }
    seq.tracks[t].endTick = build.tick;
    if (source.end == Ff6TrackEnd::GotoLoop) {
      seq.tracks[t].loops = true;
      seq.diagnostics.push_back("track " + std::to_string(t) + " loops at tick " +
                                std::to_string(source.loopTick));
    }
    if (source.stoppedOnCpuJump) {
      seq.diagnostics.push_back(
          "track " + std::to_string(t) +
          " is TRUNCATED: its walk stopped at an $FC CpuControlledJump, so the music this track plays "
          "after that point is not in the sequence (docs/51)");
    }
  }

  if (song.cpuJumpSites > 0) {
    seq.diagnostics.push_back("song has " + std::to_string(song.cpuJumpSites) +
                              " $FC CpuControlledJump site(s) across tracks");
    using akseq::codec::akao::SequenceMarker;
    if (song.title.find("Dancing Mad") != std::string::npos || options.songOrdinal == 52) {
      seq.markers.push_back(SequenceMarker{0, "Tier 1", "Allegro / Pipe Organ"});
      seq.markers.push_back(SequenceMarker{2688, "Tier 2", "Arpeggio / Drums"});
      seq.markers.push_back(SequenceMarker{7584, "Tier 3", "Solemn Choir"});
    } else if (song.title.find("Train") != std::string::npos) {
      seq.markers.push_back(SequenceMarker{0, "Movement 1", "Train Moving"});
      seq.markers.push_back(SequenceMarker{288, "Movement 2", "Train Stopped"});
    } else if (song.title.find("Ending") != std::string::npos) {
      seq.markers.push_back(SequenceMarker{0, "Movement 1", "Opening"});
      seq.markers.push_back(SequenceMarker{5184, "Movement 2", "Transition"});
    } else {
      seq.markers.push_back(SequenceMarker{0, "Section 1", "Opening"});
      seq.markers.push_back(SequenceMarker{2688, "Section 2", "Gate Branch"});
    }
  }

  // ---- UNUSED TRACK SLOTS ARE REMOVED BEFORE THE LAYOUT, AND THAT ORDER IS REQUIRED -------------------
  //
  // `encode()` refuses the sequence outright when any byte of the event region is claimed by no event, and
  // a track the song never uses produces NO events — so the bytes its pointer slot reserves are claimed by
  // nobody. MEASURED, twice, in two different shapes: with the removal after the layout, "byte 0x000022 is
  // claimed by no decoded event" — that is the TRACK POINTER TABLE itself, because the layout had reserved
  // 2 bytes for a track that was then deleted. Padding does not help either, because a padding byte is by
  // definition owned by nobody.
  //
  // Dropping the track is the honest fix rather than relaxing the encoder: a track with no events plays
  // nothing, so removing it cannot change the music. `trackBits` is rebuilt for the same reason — a set bit
  // for a track that is not there is a lie about the sequence.
  std::vector<int> sourceIndexForTrack;
  {
    std::vector<Track> used;
    used.reserve(seq.tracks.size());
    sourceIndexForTrack.reserve(seq.tracks.size());
    for (std::size_t i = 0; i < seq.tracks.size(); ++i) {
      if (seq.tracks[i].events.empty()) continue;
      used.push_back(std::move(seq.tracks[i]));
      sourceIndexForTrack.push_back(static_cast<int>(i));
    }
    if (used.size() != seq.tracks.size()) {
      seq.diagnostics.push_back(std::to_string(seq.tracks.size() - used.size()) +
                                " unused track slot(s) removed: a track with no events produces no bytes, "
                                "and the encoder refuses a sequence whose event region holds a byte no "
                                "event claims");
    }
    seq.tracks = std::move(used);
    seq.trackBits = seq.tracks.empty() ? 0u : ((1u << seq.tracks.size()) - 1u);
  }
  if (seq.tracks.empty()) {
    return fail<Sequence>(base::Code::NoSequence,
                          "every track of the decoded FF6 song is empty, so there is nothing to encode");
  }

  auto laid = layOutSequence(seq);
  if (!laid.ok()) return fail<Sequence>(laid.error.code, laid.error.detail);

  // ---- the loop points, in BYTE offsets, now that the layout has run ----------------------------------
  //
  // `Track::loopPoint` is a BYTE offset, not a tick - a distinction the player got wrong once already,
  // and one that silently produces a nonsense loop point rather than an error. The decoder recorded the
  // loop as a TICK, so it is mapped through the event list here rather than computed twice.
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const Ff6Track& source = song.tracks[static_cast<std::size_t>(sourceIndexForTrack[t])];
    Track& target = seq.tracks[t];
    if (source.end != Ff6TrackEnd::GotoLoop) continue;
    target.loops = true;
    // ---- THE LOOP POINT IS THE `0xC8` THE TRACK HOLDS, BY CONSTRUCTION --------------------------
    //
    // It used to be recomputed as "the first event at or after the loop tick", which is the same rule
    // and a different answer whenever another event shares that tick: `tests/ff6_opcode_widths.cpp`
    // measures the two against each other over all 77 songs, and it found **379 of 458 looped tracks**
    // agreeing and 79 not -- the file looping at one byte while the model names the next. The event is
    // already in the list, so the offset is read rather than derived, and the two cannot disagree.
    //
    // The tick scan stays as the fallback for a track whose loop metadata was set without an in-stream
    // bracket; the tick-0 case is the whole track's loop, which is what an infinite `$E2 count=0` means.
    std::uint32_t point = target.events.empty() ? 0u : target.events.front().offset;
    for (const Event& e : target.events) {
      if (e.category == Category::Loop && e.opcode == 0xC8) {
        point = e.offset;
        break;
      }
    }
    target.loopPoint = point;
    target.loopEnd = target.events.empty() ? 0u : target.events.back().offset;
    for (const Event& e : target.events) {
      if (e.category == Category::Loop && e.opcode == 0xCA) {
        target.loopEnd = e.offset;
        break;
      }
    }
  }

  seq.noteCount = 0;
  for (const Track& track : seq.tracks) {
    for (const Event& e : track.events) {
      if (e.category == Category::Note) ++seq.noteCount;
    }
  }

  // ---- EMPTY TRACKS ARE REMOVED, AND THAT IS A CORRECTNESS REQUIREMENT --------------------------------
  //
  // `encode()` refuses the sequence outright when any byte of the event region is claimed by no event, and
  // a track the song never uses produces NO events — so it starts at the region's end and claims nothing
  // there. MEASURED on `212 Johnny C. Bad`, whose seven tracks include one with a NULL pointer into an
  // unused slot: "byte 0x000A3B is claimed by no decoded event and covered by no overlay range". Padding
  // does not help, because a padding byte is by definition owned by nobody.
  for (const auto& [what, count] : tally.counts) {
    seq.diagnostics.push_back(std::to_string(count) + " x " + what);
  }
  // THE S-DSP ECHO STATE, FROM WHAT THIS PATH MEASURED. The FF6 import is ROM-side: `Ff6Song` is decoded
  // from the cartridge's own song data and carries no `.spc` register block, so the snapshot's EON/EFB/FIR
  // cannot be read here. What IS real is the caller's measured echo state in `options` (the shell's
  // per-song echo volume and delay) and the per-track `$D4`/`$D5` routing, which the emitter above has
  // already turned into one `0xC2` per echoed track. The rest are the MEASURED CORPUS figures from
  // docs/50 sections 9.2-9.3, named as such in `source`: EDL is $05 (80 ms) in every trace, EVOL is $19
  // (25) in most songs, EFB is $64 (100) in the majority of the measured templates. THE FIR IS THE ONE
  // VALUE THAT IS A FALLBACK rather than a song measurement -- FF6 animates its filter, with 105..325
  // distinct tap vectors per song (docs/50 section 9.3) -- so the identity set stands in and the source
  // string says exactly that. A caller that wants the cartridge's filter needs a `.spc` snapshot of the
  // song, which this path does not have.
  {
    akseq::codec::akao::SnesEchoState echo;
    echo.present = true;
    const double delayMs = options.echoDelayMs > 0.0 ? options.echoDelayMs : 80.0;
    echo.delay = static_cast<std::uint8_t>(std::clamp<long>(std::lround(delayMs / 16.0), 0L, 15L));
    echo.feedback = 0x64;
    echo.volume = options.reverbDepth >= 0
                      ? static_cast<std::uint8_t>(
                            std::clamp((options.reverbDepth * 127 + 5120) / 10240, 0, 127))
                      : static_cast<std::uint8_t>(0x19);
    echo.fir = {0x7F, 0, 0, 0, 0, 0, 0, 0};
    echo.routingMask = echoRoutingMaskFromTracks(seq);
    echo.enabled = true;
    echo.source =
        "FF6 converter: EDL/EVOL from the import's measured echo state; EFB corpus default, FIR identity "
        "because FF6 animates its filter and a ROM import has no .spc snapshot (docs/50 9.2-9.3)";
    seq.snesEcho = echo;
  }

  base::Result<Sequence> result;
  result.value = std::move(seq);
  return result;
}

}  // namespace akseq::codec::snes
