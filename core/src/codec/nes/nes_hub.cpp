// Landing FF1 in the document model — see nes_hub.h for the commitments this implements
// (docs/40 §3, docs/39 §1, docs/36 §2-§4).

#include "akseq/codec/nes/nes_hub.h"

#include "akseq/codec/nes/nes_bank.h"  // the program-number contract (nesProgramNumber)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace akseq::codec::nes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::kPpqn;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;
using akseq::codec::akao::VibratoShape;

std::int32_t masterTick(std::int32_t sourceTick) noexcept {
  return sourceTick * kNesTicksToMaster;
}

// THE FRAME LAW (see nes_hub.h). One NES frame is `2 * bpm / 150` master ticks, which is exactly
// `kNesTicksToMaster` at the 150 BPM frame law and 2.2 ticks at Battle 2's 165.
double nesFrameTicks(double bpm) noexcept {
  if (!(bpm > 0.0)) bpm = 150.0;
  return static_cast<double>(kNesTicksToMaster) * bpm / 150.0;
}

std::int32_t nesFrameTicksRounded(double bpm) noexcept {
  const double ticks = nesFrameTicks(bpm);
  return static_cast<std::int32_t>(ticks + 0.5);
}

// The first cycle's length in frames: the holds up to the point the offset sequence would repeat.
// A two-level square sums the two holds; a slide (one offset, or a run that never repeats) has no
// cycle and returns 0, which leaves the rate at 0 and tells the codec the shape is a one-shot.
double cycleFramesOf(const std::vector<int>& deltas, const std::vector<int>& holds) {
  if (deltas.size() < 2) return 0.0;
  // The cycle is the shortest prefix whose length is >= 2 and whose offset pattern repeats from the
  // start. For the two-level vibrato that is exactly two entries.
  for (std::size_t length = 2; length <= deltas.size(); ++length) {
    if (deltas.size() % length != 0) continue;
    bool repeats = true;
    for (std::size_t i = length; i < deltas.size(); ++i) {
      if (deltas[i] != deltas[i - length]) {
        repeats = false;
        break;
      }
    }
    if (!repeats) continue;
    double frames = 0.0;
    for (std::size_t i = 0; i < length; ++i) frames += static_cast<double>(holds[i]);
    return frames;
  }
  // No repeating prefix: a one-shot figure. Its own span is still the shape's duration, which is
  // not a rate — leave it 0 so nothing arms a free-running LFO for it.
  return 0.0;
}

// THE MODEL'S VIBRATO PAYLOAD FROM A DECODED PITCH ENVELOPE, whatever format it arrived in. Both
// games' engines count their envelope in FRAMES, so the delay crosses through the frame law here;
// the amplitude stays in the source's own period units, because the codec is what knows the note.
//
// `levels` counts DISTINCT offsets after the delay: 2 is a two-level square (what every NES vibrato
// is, and what AKAO's shape 1 is), 1 is a one-way slide, and more is one of FF3's stepped figures
// that AKAO's symmetric bipolar LFO can only approximate — the codec tallies which it got.
//
// THE RATE COMES FROM THE SHAPE'S OWN FRAME COUNTS, and this is the one place the NES rate is known:
// a square in period-offset space has a full cycle of the SUM OF ITS HOLDS, so an alternation of two
// 6-frame holds is 60.0988/12 = 5.008 Hz — the rate the song-42 hardware trace measures.
VibratoShape vibratoFromSteps(std::int32_t delayFrames, const std::vector<int>& deltas,
                              const std::vector<int>& holds, bool loops, double bpm) {
  VibratoShape shape;
  shape.delayTicks = static_cast<std::int32_t>(
      std::lround(static_cast<double>(delayFrames) * nesFrameTicks(bpm)));
  shape.loops = loops;
  std::set<int> distinct;
  for (const int delta : deltas) distinct.insert(delta);
  shape.levels = static_cast<int>(distinct.size());
  // THE SWING IS THE PEAK-TO-PEAK OF THE CUMULATIVE OFFSET, NOT THE LARGEST STEP.
  //
  // docs/38 §4.1: "offsets are RELATIVE AND CUMULATIVE on the period register". So every two-level NES
  // vibrato - `-1:6 +1:6` looping, the shape the hardware trace verifies - runs the period between base
  // and base-1: a swing of ONE period unit, i.e. HALF a unit either side of its centre. Taking the largest
  // STEP (`|+1| = 1`) as the amplitude made the AKAO vibrato twice as wide as the hardware's - measured on
  // FF3 "Resting at the Inn": the exported `0xB5` depth was 8 (8.1 cents) where one period unit at C5 is
  // only 4 cents either side. The user's report on that song is "sounds like a detune is being missed":
  // the hardware's wobble is narrow and sits half a unit off the written pitch; ours was twice as wide and
  // centred on it.
  long long low = 0;
  long long high = 0;
  {
    long long running = 0;
    const std::size_t count = std::min(deltas.size(), holds.size());
    for (std::size_t i = 0; i < count; ++i) {
      running += deltas[i];
      low = std::min(low, running);
      high = std::max(high, running);
    }
  }
  const int peakToPeak = static_cast<int>(high - low);
  shape.amplitude = std::max(1, peakToPeak);
  const double cycleFrames = cycleFramesOf(deltas, holds);
  if (cycleFrames > 0.0) shape.rateHz = 60.0988 / cycleFrames;
  return shape;
}

// The common shape of every landed event: the source's own byte in `opcode`/`raw`, the canonical
// category, and the master tick. `operandBytes` says how many of `raw` are meaningful.
Event landedEvent(Category category, const char* mnemonic, std::uint8_t sourceOpcode,
                  std::uint8_t operand, std::int32_t tick, std::int32_t deltaTime) {
  Event event;
  event.opcode = sourceOpcode;
  event.category = category;
  event.mnemonic = mnemonic;
  event.tick = tick;
  event.deltaTime = deltaTime;
  event.operand = operand;
  event.raw[0] = sourceOpcode;
  event.operandBytes = 1;
  return event;
}

// =============================================================================================
// THE PITCH ENVELOPE: THE LFO OR THE SLIDE, WHICHEVER IT ACTUALLY IS
// =============================================================================================
//
// A decoded NES pitch envelope is a run of (frames, signed period-unit offset) steps with an optional
// loop, and the driver applies each step's offset CUMULATIVELY to the period LOW byte, holding it for
// that step's frames and restarting the run at every note-on (docs/37 §3.2, docs/38 §4.1). One
// mechanism, two audibly different things:
//
//   * an **LFO** — the offsets average out over the cycle, so the note wobbles in place. Env 0
//     (`-1:4 +1:4` looping) and env 7 (`+0:24 -1:6 +1:6` looping, the one the hardware trace in
//     docs/43 §2.5 verifies) are the two the corpus leans on. That is AKAO's `0xB4`/`0xB5` vibrato, and
//     the decoded shape travels on the arm event exactly as before (`VibratoShape`).
//   * a **SLIDE** — they do not, so the pitch ENDS somewhere else: env 4's one-frame `-1` blip, env 8's
//     one-way `-1` every 4 frames, the 50/24-frame lead-in offset of env 2 and env 9, and env 12's
//     one-shot stepping figure. FF2's one-shot `$BEC4`/`$BEF9`/`$BEFB`/`$BEFD` are the same thing, and
//     docs/39 §4.2 names the target for them: one-shot `D6`/`A4` slides, length = the envelope's own
//     frames.
//
// THE TABLE THE CLASSIFIER READS IS THE DECODER'S OWN, and `nes_slide_diag --envelopes` prints it (all
// sixteen, as `wait:offset`). docs/56 §5 records that docs/38 §4.1 and docs/43 §2.3 each disagree with
// it on several rows — the decoder is what the app plays and what this conversion is a function of, and
// the disagreement is an open item rather than something a comment can settle.
//
// ARMING A SLIDE AS A VIBRATO IS NOT A NEAR MISS, IT IS THE OPPOSITE GESTURE. AKAO's `0xB4`
// free-runs a square where the hardware moved once. Measured before this existed: FF3 env 9 (a one-off
// pitch drop and then a long hold) was armed as a 6.25 Hz square LFO carrying the drop's depth, and
// FF2's `$BEFB` (a continuous rise, +1 period unit per frame) as the same 6.25 Hz square — a wobble
// where the source had a glide. So the vibrato arm now requires the shape to actually TURN AROUND, and
// every net movement lands per note as its own `PitchSlide`, which the model → AKAO codec emits as
// `0xA4` — the opcode the player glides on, the piano roll bends with, and the Pitch Wheel lane draws.

// A pitch envelope in the two arrays the simulation needs, whichever game it came from. Both decoders
// already store exactly this (FF2's `Step::waitFrames`/`delta` with `loopOffset`, FF3's
// `Step::frames`/`offset` with `loopStep`), so the adapters are the only game-specific part.
struct PitchEnvelopeSteps {
  std::vector<int> frames;   // how long each offset is held
  std::vector<int> offsets;  // signed 2A03 period units, applied cumulatively
  int loopStep = -1;         // the step the driver returns to (-1 = the envelope terminates)
  [[nodiscard]] bool empty() const noexcept { return offsets.empty(); }
};

PitchEnvelopeSteps pitchStepsFromFf2(const Ff2PitchEnvelope& envelope) {
  PitchEnvelopeSteps out;
  for (const Ff2PitchEnvelope::Step& step : envelope.steps) {
    out.frames.push_back(static_cast<int>(step.waitFrames));
    out.offsets.push_back(static_cast<int>(step.delta));
  }
  out.loopStep = envelope.loopOffset;
  return out;
}

PitchEnvelopeSteps pitchStepsFromFf3(const Ff3PitchEnvelope& envelope) {
  PitchEnvelopeSteps out;
  for (const Ff3PitchEnvelope::Step& step : envelope.steps) {
    out.frames.push_back(static_cast<int>(step.frames));
    out.offsets.push_back(static_cast<int>(step.offset));
  }
  out.loopStep = envelope.loopStep;
  return out;
}

// The vibrato shape of a decoded envelope: the leading zero-offset run is the arming delay and the
// rest are the swings (exactly what `vibratoFromSteps` has always taken). One function for both games,
// because the only difference between them was the field names.
VibratoShape vibratoFromPitchSteps(const PitchEnvelopeSteps& envelope, double bpm) {
  std::int32_t delayFrames = 0;
  std::vector<int> deltas;
  std::vector<int> holds;
  bool moving = false;
  for (std::size_t i = 0; i < envelope.offsets.size(); ++i) {
    if (!moving && envelope.offsets[i] == 0) {
      delayFrames += static_cast<std::int32_t>(envelope.frames[i]);
      continue;
    }
    moving = true;
    deltas.push_back(envelope.offsets[i]);
    holds.push_back(envelope.frames[i]);
  }
  return vibratoFromSteps(delayFrames, deltas, holds, envelope.loopStep >= 0, bpm);
}

// ONE PASS THROUGH THE ENVELOPE, as one note hears it. The run is bounded by the note's own frame
// count; once a non-looping envelope ends, its last offset simply STAYS (the driver has nothing left
// to apply), which is why the average below counts those frames too.
struct PitchEnvelopeRun {
  int unitsAtEnd = 0;      // the cumulative offset when the note stops sounding
  double meanUnits = 0.0;  // its average over the pass: where the note's CENTRE went
  int movedAtFrame = 0;    // the frame the last offset change landed on (0 = it changed at note-on)
  int turns = 0;           // direction changes: >= 2 means the shape wobbles as well as drifting
  int spanFrames = 0;      // frames actually simulated
};

PitchEnvelopeRun runPitchEnvelope(const PitchEnvelopeSteps& envelope, int frames) {
  PitchEnvelopeRun run;
  const int count = static_cast<int>(envelope.offsets.size());
  if (count == 0 || frames <= 0) return run;
  long long state = envelope.offsets[0];
  int remaining = std::max(envelope.frames[0], 1);
  int index = 0;
  int direction = state > 0 ? 1 : (state < 0 ? -1 : 0);
  long long previous = state;
  long long sum = 0;
  bool ended = false;
  for (int f = 0; f < frames; ++f) {
    if (!ended && remaining <= 0) {
      int next = index + 1;
      if (next >= count) {
        if (envelope.loopStep < 0) {
          ended = true;  // the envelope ran out: the last offset stays in force
        } else {
          next = std::clamp(envelope.loopStep, 0, count - 1);
        }
      }
      if (!ended) {
        index = next;
        state += envelope.offsets[static_cast<std::size_t>(index)];
        remaining = std::max(envelope.frames[static_cast<std::size_t>(index)], 1);
        if (envelope.offsets[static_cast<std::size_t>(index)] != 0) run.movedAtFrame = f;
        const int step = state > previous ? 1 : (state < previous ? -1 : 0);
        if (step != 0) {
          if (direction != 0 && step != direction) ++run.turns;
          direction = step;
          previous = state;
        }
      }
    }
    sum += state;
    ++run.spanFrames;
    if (!ended) --remaining;
  }
  run.unitsAtEnd = static_cast<int>(state);
  run.meanUnits =
      run.spanFrames > 0 ? static_cast<double>(sum) / static_cast<double>(run.spanFrames) : 0.0;
  return run;
}

// WHETHER THE SHAPE IS AN LFO AT ALL, which is a property of the SHAPE and not of a note — so it can
// ride on the arm event with the vibrato. A probe long enough for a looping shape to come round many
// times: a wobble turns around at least twice, a one-way movement never does (which is precisely the
// distinction `0xB4` cannot make).
bool pitchEnvelopeIsVibrato(const PitchEnvelopeSteps& envelope) {
  constexpr int kProbeFrames = 4096;  // 68 s of frames: longer than any note these engines play
  return runPitchEnvelope(envelope, kProbeFrames).turns >= 2;
}

// THE GLIDES ONE NOTE OWES, in period units and frames.
//
// WHY A NOTE CAN OWE SEVERAL, and why they are not all one ramp. The drivers' own law is a
// STAIRCASE: `period_low += offset`, held for that step's frames (docs/37 §3.2, docs/38 §4.1), and
// what it produces is a pitch that moves in steps. `0xA4` is a linear ramp IN SEMITONES, which is the
// same domain pitch lives in, so the two agree exactly where the source's steps are fine — a
// single-step loop like FF2's `$BEFB` (`+1` every frame) or FF3 env 8 (`-1` every 4 frames) is a
// constant slope and one glide reproduces it exactly. They do NOT agree when the staircase is coarse:
// FF2's `$BEC4` (`+0:4 +1:15` end) changes the pitch once, four frames in, and holds it for fifteen —
// one ramp across the whole note would turn a step into a slow bend. A coarse staircase therefore lands
// as ONE GLIDE PER STEP — the run of `0xA4`s the piano roll's per-note slide list and the Pitch Wheel
// lane were built to draw (docs/21 §17.4's siren is the same shape: a run of slides on one held voice).
//
// The split is the number of movements, not their size: up to `kMaxGlidesPerNote` steps within the note
// is a staircase and each step is reproduced exactly; beyond that the note is sampled into that many
// PIECES instead, because the source's own period-linear slope is slightly COMPRESSIVE in semitones (a
// fixed period-unit step is 13.8 cents at `$7D` and 6.8 at `$FF`), and one ramp across a long glide would
// leave the interior short of the source. The chord error of a piecewise-linear fit falls with the square
// of the segment length, so 32 pieces put the residual well under one source step — while 60+ events per
// note would be a file rather than a gesture.
constexpr int kMaxGlidesPerNote = 32;
struct PitchGlide {
  int atFrame = 0;  // when the glide starts, counted in frames from the note-on
  int frames = 1;   // how long it takes
  int units = 0;    // the CUMULATIVE period-unit offset it lands on
};

// ONE MOVEMENT: at `frame` the cumulative offset became `units`.
struct PitchEnvelopeMove {
  int frame = 0;
  int units = 0;
};

// The movements a note's pass actually makes (a step whose offset is 0 changes nothing and is not one).
std::vector<PitchEnvelopeMove> pitchMoves(const PitchEnvelopeSteps& envelope, int frames) {
  std::vector<PitchEnvelopeMove> moves;
  const int count = static_cast<int>(envelope.offsets.size());
  if (count == 0 || frames <= 0) return moves;
  int state = 0;
  int index = 0;
  int remaining = std::max(envelope.frames[0], 1);
  for (int f = 0; f < frames; ++f) {
    if (remaining <= 0) {
      int next = index + 1;
      if (next >= count) {
        if (envelope.loopStep < 0) break;  // the envelope ran out: the last offset stays
        next = std::clamp(envelope.loopStep, 0, count - 1);
      }
      index = next;
      const int offset = envelope.offsets[static_cast<std::size_t>(index)];
      remaining = std::max(envelope.frames[static_cast<std::size_t>(index)], 1);
      if (offset != 0) {
        state += offset;
        moves.push_back(PitchEnvelopeMove{f, state});
      }
    } else if (f == 0) {
      // The first step applies at the note-on, whether or not its offset is zero.
      const int offset = envelope.offsets[0];
      if (offset != 0) {
        state += offset;
        moves.push_back(PitchEnvelopeMove{0, state});
      }
    }
    --remaining;
  }
  return moves;
}

// The cumulative offset the driver is holding DURING frame `frame` of a pass (frames are 0-based: a
// one-frame run is the state after the first step).
int pitchUnitsAtFrame(const PitchEnvelopeSteps& envelope, int frame) {
  return runPitchEnvelope(envelope, frame + 1).unitsAtEnd;
}

// WHAT A NOTE'S ENVELOPE ASKS FOR, before the note's key — and therefore the semitones — is known. The
// caller turns it into glides; this half stays in the source's own period units.
struct PitchStory {
  bool plausible = false;    // there is a movement to carry at all
  bool driftingLfo = false;  // the wobble is the vibrato's `0xB4`; this is the CENTRE it moves to
  int driftUnits = 0;
  int firstFrame = 0;        // the frame the first offset change lands on
  int lastFrame = 0;         // and the frame of the last one
  bool exact = false;        // few enough changes to reproduce ONE GLIDE PER SOURCE STEP
  std::vector<PitchEnvelopeMove> moves;  // exact mode: the steps themselves
  std::vector<int> unitsByFrame;         // curve mode: the offset during `firstFrame + i`
};

PitchStory pitchStoryForNote(const PitchEnvelopeSteps& envelope, int noteFrames) {
  PitchStory story;
  if (envelope.empty() || noteFrames <= 0) return story;
  const PitchEnvelopeRun run = runPitchEnvelope(envelope, noteFrames);
  if (run.turns >= 2) {
    // A SHAPE THAT WOBBLES AND DRIFTS IS TWO FACTS, and neither is dropped: the wobble is the
    // vibrato's `0xB4`, and the slide carries the CENTRE it moves to over the note's whole span. The
    // threshold is one WHOLE period unit (not a rounding): every two-level NES vibrato sits half a
    // unit below its written pitch (docs/43 §2.5's trace holds `$7D`/`$7E` for a note written at
    // `$7E`), and turning that half unit into a slide would put a permanent detune and a visible bend
    // on every note of a song that has no slide in it at all.
    if (std::fabs(run.meanUnits) < 1.0) return story;
    story.plausible = true;
    story.driftingLfo = true;
    story.driftUnits = static_cast<int>(std::lround(run.meanUnits));
    return story;
  }
  story.moves = pitchMoves(envelope, noteFrames);
  if (story.moves.empty()) return story;
  story.plausible = true;
  story.firstFrame = story.moves.front().frame;
  story.lastFrame = std::max(story.firstFrame, run.movedAtFrame);
  story.exact = story.moves.size() <= static_cast<std::size_t>(kMaxGlidesPerNote);
  if (story.exact || story.lastFrame <= story.firstFrame) return story;
  // CURVE MODE: the source moves on more frames than the format should carry events for, so the caller
  // follows its CURVE rather than its steps. The whole trajectory is materialised here (one entry per
  // frame, a few hundred at most) because the caller has to evaluate it in SEMITONES — the fit's domain,
  // and a domain this function cannot know without the note's key.
  const int span = story.lastFrame - story.firstFrame;
  story.unitsByFrame.resize(static_cast<std::size_t>(span + 1));
  for (int i = 0; i <= span; ++i) {
    story.unitsByFrame[static_cast<std::size_t>(i)] =
        pitchUnitsAtFrame(envelope, story.firstFrame + i);
  }
  return story;
}

// THE PERIOD-UNIT OFFSET, AS THE SEMITONES `0xA4` CARRIES. The driver adds the offset to the period
// LOW byte and never writes the high byte (docs/37 §3.2, docs/38 §4.1), so the offset moves the low
// byte and saturates at `$00`/`$FF` — the source's own "a slide abruptly stops at the nearest
// boundary". A POSITIVE offset RAISES the period, which LOWERS the pitch, so the semitones come out
// negative for a positive offset; that sign is the one thing this conversion must not get wrong.
int pitchSlideSemitones(int key, int units, NesImportTally& tally) {
  if (units == 0) return 0;
  const double period = nesPitchPeriodForNote(key);
  if (period <= 0.0) return 0;
  const int whole = static_cast<int>(std::lround(period));
  const int low = whole & 0xFF;
  const int high = whole - low;
  const int moved = std::clamp(low + units, 0, 255);
  if (moved != low + units) ++tally.pitchSlidePeriodClamps;
  const double target = static_cast<double>(high + moved);
  if (target <= 0.0) return 0;
  const int rounded = static_cast<int>(std::lround(12.0 * std::log2(static_cast<double>(whole) / target)));
  if (rounded < -127 || rounded > 127) ++tally.pitchSlideRangeClamps;
  return std::clamp(rounded, -127, 127);
}

// LAND THE GLIDES A NOTE OWES, if the envelope says it owes any. The events are pushed by the caller
// BEFORE the note they belong to, so the codec's cursor is still on the note's own tick and the piano
// roll attaches the bends to this note (a slide at a note's own tick belongs to it, not to the note
// before, whose span ends exactly there). Returns how many landed.
int landPitchSlides(const PitchEnvelopeSteps& envelope, int noteKey, int spanTicks, double bpm,
                    std::int32_t noteTick, std::vector<Event>& out, NesImportTally& tally) {
  if (envelope.empty() || noteKey < 0 || spanTicks <= 0) return 0;
  const double frameTicks = nesFrameTicks(bpm);
  if (!(frameTicks > 0.0)) return 0;
  const int frames =
      std::max(1, static_cast<int>(std::lround(static_cast<double>(spanTicks) / frameTicks)));
  const PitchStory story = pitchStoryForNote(envelope, frames);
  const bool trace = debugEnvSet("AKSEQ_NES_SLIDE_DEBUG");
  if (trace) {
    // THE ENVELOPE ITSELF, printed once per note: the offsets and holds the conversion is a function of,
    // so a doubtful landing can be checked against the ROM's own bytes (nes_ff2.h / nes_ff3.h).
    std::printf("slide-envelope loop=%d key=%d noteFrames=%d mode=%s:", envelope.loopStep, noteKey,
                frames, story.driftingLfo ? "lfo-drift" : (story.exact ? "steps" : "curve"));
    for (std::size_t i = 0; i < envelope.offsets.size(); ++i) {
      std::printf(" %+d:%d", envelope.offsets[i], envelope.frames[i]);
    }
    std::printf("\n");
  }
  if (!story.plausible) return 0;

  // THE GLIDES, IN SEMITONES — the domain `0xA4` and pitch both live in. The source's slope is linear in
  // PERIOD, so a fixed period-unit step is a SHRINKING number of cents as the period grows (13.8 c at
  // `$7D`, 6.8 at `$FF`); every value below is therefore computed from the source's own cumulative offset
  // at that frame through the low-byte law, and the curve mode anchors its nodes on the frames where the
  // source's own semitone value changes. Nothing here is a straight-line fit across a curve.
  struct Landed {
    int atFrame = 0;
    int frames = 1;
    int semitones = 0;
  };
  std::vector<Landed> planned;
  const auto semisOf = [&](int units) { return pitchSlideSemitones(noteKey, units, tally); };
  if (story.driftingLfo) {
    planned.push_back(Landed{0, frames, semisOf(story.driftUnits)});
  } else if (story.exact) {
    // A COARSE STAIRCASE IS THE GESTURE, reproduced step for step: each glide is as short as the format
    // can say (a 1-tick `0xA4`), which is the jump the source itself makes at that frame. A step whose
    // semitone value repeats the one before it carries no new information and is dropped.
    for (const PitchEnvelopeMove& move : story.moves) {
      const int semitones = semisOf(move.units);
      if (!planned.empty() && planned.back().semitones == semitones) continue;
      planned.push_back(Landed{move.frame, 1, semitones});
    }
  } else {
    // CURVE MODE: one node where the source's own semitone value changes, each glide spanning the frames
    // to the next node, so the trajectory between nodes is the format's own interpolation and the nodes
    // themselves sit exactly on the source's curve.
    std::vector<Landed> nodes;
    int previousSemis = semisOf(story.unitsByFrame.front());
    int previousFrame = story.firstFrame;
    for (std::size_t i = 1; i < story.unitsByFrame.size(); ++i) {
      const int semitones = semisOf(story.unitsByFrame[i]);
      if (semitones == previousSemis) continue;
      const int at = story.firstFrame + static_cast<int>(i);
      nodes.push_back(Landed{previousFrame, at - previousFrame, semitones});
      previousSemis = semitones;
      previousFrame = at;
    }
    if (nodes.size() <= static_cast<std::size_t>(kMaxGlidesPerNote)) {
      planned = nodes;
    } else {
      // A MOVEMENT BIGGER THAN THE CAP keeps every n-th node, ALWAYS INCLUDING THE LAST, so the glide still
      // lands on the source's endpoint. The intermediate nodes are the source's own values, so this is
      // decimation of a correct curve rather than a fit to an invented one — and it is counted.
      const std::size_t stride =
          (nodes.size() + static_cast<std::size_t>(kMaxGlidesPerNote) - 1) /
          static_cast<std::size_t>(kMaxGlidesPerNote);
      int from = story.firstFrame;
      for (std::size_t i = stride - 1; i < nodes.size(); i += stride) {
        const int at = nodes[i].atFrame + nodes[i].frames;
        planned.push_back(Landed{from, std::max(1, at - from), nodes[i].semitones});
        from = at;
      }
      const Landed& last = nodes.back();
      const int lastAt = last.atFrame + last.frames;
      if (planned.empty() || planned.back().semitones != last.semitones) {
        planned.push_back(Landed{from, std::max(1, lastAt - from), last.semitones});
      }
      ++tally.pitchSlideDecimated;
    }
  }

  int landed = 0;
  for (const Landed& glide : planned) {
    if (glide.semitones == 0) continue;
    const std::int32_t at =
        noteTick + static_cast<std::int32_t>(std::lround(static_cast<double>(glide.atFrame) * frameTicks));
    const int rawLength =
        static_cast<int>(std::lround(static_cast<double>(glide.frames) * frameTicks));
    if (rawLength > 255) ++tally.pitchSlideLengthClamps;
    const int length = std::clamp(rawLength, 1, 255);
    if (trace) {
      std::printf("slide-trace key=%d span=%d frames=%d atFrame=%d glideFrames=%d semitones=%+d "
                  "length=%d tick=%d\n",
                  noteKey, spanTicks, frames, glide.atFrame, glide.frames, glide.semitones, length,
                  noteTick);
    }
    Event event = landedEvent(Category::Control, kPitchSlideMnemonic, 0,
                              static_cast<std::uint8_t>(glide.semitones & 0xFF), at, 0);
    event.raw[0] = static_cast<std::uint8_t>(length);
    event.raw[1] = static_cast<std::uint8_t>(glide.semitones & 0xFF);
    event.operandBytes = 2;
    event.operand = glide.semitones;
    event.signedOperand = glide.semitones;
    out.push_back(event);
    ++tally.pitchSlides;
    ++landed;
  }
  return landed;
}

// =============================================================================================
// THE FF3 HARDWARE SWEEP, AS THE SLIDE IT IS (`$F8`, docs/38 §2.5)
// =============================================================================================
//
// FF3 is the only one of these three engines that reaches the 2A03's sweep unit: `$F8 eppp nsss` writes
// `$4001`/`$4005`, and while the sweep is enabled the APU moves the channel's period every `p+1`
// HALF-frames (the unit is clocked at 120 Hz), by `period >> shift`, in the direction `n` selects. FF1
// force-disables the sweep on every period write (`LDA #%01111111 / STA $4001`,
// `scratch/ff1dis/bank_0D.asm:1454-1455`) and uses it only for the world-map error sound effect, and
// FF2 has no sweep command at all (`$F8-$FB` are its loop begins, docs/37 §2.3) — so this is FF3's.
//
// It is a SLIDE and not an LFO for exactly the reason a one-way envelope is: the period never comes
// back. The sweep's own law is geometric (each update moves a fixed FRACTION of the current period)
// while `0xA4` is linear in semitones, so the two agree at the endpoints and not in between — the
// approximation the tally names rather than hides.
bool landSweepSlide(int sweepByte, int noteKey, int spanTicks, double bpm, std::int32_t noteTick,
                    std::vector<Event>& out, NesImportTally& tally) {
  const bool enabled = (sweepByte & 0x80) != 0;
  // A WRITTEN `$F8` WITH THE ENABLE BIT CLEAR IS A STATE WRITE, NOT A SLIDE, and that is the common
  // case in the ROM: the unit computes its target even while disabled, so the driver has to keep the
  // negate bit set to avoid the target-period mute (docs/38 §2.5). Measuring it is the whole point of
  // this branch being able to say no.
  if (debugEnvSet("AKSEQ_NES_SLIDE_DEBUG") && sweepByte != 0) {
    std::printf("sweep-trace byte=$%02X enabled=%d period=%d negate=%d shift=%d key=%d span=%d\n",
                sweepByte & 0xFF, enabled ? 1 : 0, (sweepByte >> 4) & 0x07, (sweepByte & 0x08) ? 1 : 0,
                sweepByte & 0x07, noteKey, spanTicks);
  }
  if (!enabled || noteKey < 0 || spanTicks <= 0) return false;
  const int periodCode = (sweepByte >> 4) & 0x07;  // one update every `periodCode + 1` half-frames
  const bool negate = (sweepByte & 0x08) != 0;     // 0 = the period grows (pitch falls), 1 = it shrinks
  const int shift = sweepByte & 0x07;
  const double frameTicks = nesFrameTicks(bpm);
  if (!(frameTicks > 0.0)) return false;
  const double frames = static_cast<double>(spanTicks) / frameTicks;
  const double updates = frames * 2.0 / static_cast<double>(periodCode + 1);
  const double start = nesPitchPeriodForNote(noteKey);
  if (start <= 0.0) return false;
  const double ratio = 1.0 + (negate ? -1.0 : 1.0) * std::pow(2.0, -static_cast<double>(shift));
  // THE APU'S OWN RAILS, because a sweep that runs past them stops there: the 11-bit period bottoms out
  // at 8 and tops out at $7FF, and past 54.6 Hz / 12.4 kHz the unit MUTES the channel rather than sliding
  // on (docs/38 §2.5). A sequence cannot switch a voice off from a slide, so the glide is shortened to
  // the frame the rail is reached; after it the target holds the rail period. That is the closest a `0xA4`
  // can come, and it is counted rather than hidden.
  const double rail = negate ? 8.0 : 2047.0;
  const double unclamped = start * std::pow(ratio, std::min(updates, 20000.0));
  double end = unclamped;
  double glideFrames = frames;
  if (!(end >= 8.0 && end <= 2047.0)) {  // also catches an infinite growth from a large shift/update count
    ++tally.sweepRailsHit;
    end = rail;
    const double logRatio = std::log(ratio);
    if (std::fabs(logRatio) > 1e-9) {
      const double updatesToRail = std::log(rail / start) / logRatio;
      if (updatesToRail > 0.0) {
        glideFrames = updatesToRail * static_cast<double>(periodCode + 1) / 2.0;
      }
    }
    if (!(glideFrames < frames)) glideFrames = frames;
  }
  const int semitones =
      std::clamp(static_cast<int>(std::lround(12.0 * std::log2(start / end))), -127, 127);
  if (debugEnvSet("AKSEQ_NES_SLIDE_DEBUG")) {
    std::printf("sweep-law byte=$%02X frames=%.1f updates=%.1f ratio=%.4f start=%.1f end=%.1f "
                "glideFrames=%.1f -> %+d st\n",
                sweepByte & 0xFF, frames, updates, ratio, start, end, glideFrames, semitones);
  }
  if (semitones == 0) return false;
  // THE LENGTH IS IN TICKS. The sweep runs for as long as the channel sounds AND the rail allows, so the
  // glide spans that many frames of the note; `0xA4`'s length is one byte, so a note longer than 255 ticks
  // gets a glide that lands early and holds — counted.
  const int glideTicks = static_cast<int>(std::lround(glideFrames * frameTicks));
  if (glideTicks > 255) ++tally.pitchSlideLengthClamps;
  const int length = std::clamp(glideTicks, 1, 255);
  Event event = landedEvent(Category::Control, kPitchSlideMnemonic, 0,
                            static_cast<std::uint8_t>(semitones & 0xFF), noteTick, 0);
  event.raw[0] = static_cast<std::uint8_t>(length);
  event.raw[1] = static_cast<std::uint8_t>(semitones & 0xFF);
  event.operandBytes = 2;
  event.operand = semitones;
  event.signedOperand = semitones;
  out.push_back(event);
  ++tally.pitchSlides;
  ++tally.sweepSlides;
  return true;
}

// The FF1 length table in force, in frames: `lut_NoteLengths` indexed [tempoTable * 16 + code]
// (docs/36 §3). The tempo table a track is in comes from its own `$F9-$FE` command, which is why
// this is resolved per track rather than once per song.
std::int32_t framesForLength(int tempoTable, int lengthCode) {
  const auto lengths = ff1TempoLengths();
  const std::size_t index =
      static_cast<std::size_t>(tempoTable) * static_cast<std::size_t>(kFf1LengthCodeCount) +
      static_cast<std::size_t>(lengthCode);
  return index < lengths.size() ? static_cast<std::int32_t>(lengths[index]) : 0;
}

// --- one source track -------------------------------------------------------
//
// THE TRACE IS NOT THE SEQUENCE. The decoder's event log is a TRACE: a counted loop's body appears
// in it once per play, because the walk really walks it again. The document model expresses that
// repetition as a loop EDGE with a count (docs/40 §3 item 4, "loops as edges"), so the landing
// keeps the FIRST visit to each source offset and drops the replays, carrying its own single-pass
// master tick — the same shape an AKAO track has (one `LoopStart`, one `LoopUntil count`).
// THE VOICE A CHANNEL *IS*, SEEDED WHEN THE STREAM NEVER NAMES ONE. A NES channel's timbre normally
// arrives as a command — `$E0-$EF`'s envelope in FF1, `$F6` in FF2, `$F5-$F7` in FF3 — but not every
// stream sends one: FF2 song 18's triangle track has no `$F6` at all. A track with NO instrument
// event falls back to the bank's program 0, and program 0 is always Pulse12, so that triangle played
// as a 12.5% pulse. That is the user's second report verbatim: "channel 3 should always be the
// triangle; it doesn't sound like one" (and the same gap made the FF3 kick a pulse and the FF3 noise
// channel a pulse before the FF3 seed). Seeding the channel's OWN voice at tick 0 fixes the whole
// class, and a real timbre later in the stream still overrides it, because it lands later.
void seedChannelVoiceIfUnnamed(Track& track, NesVoiceIndex voice, NesImportTally& tally) {
  for (const Event& event : track.events) {
    // `mnemonic` is a `const char*` interned literal, so it is compared by CONTENT: an address
    // compare (C4130) would compare pointers and silently never match. "EnvPattern" counts as naming
    // the voice too: FF1's `$E0-$EF` is its instrument command (docs/36 §2.2) and carries the program
    // number on the bank's contract.
    //
    // AND IT ONLY COUNTS AT TICK 0. A timbre command later in the stream does not name the voice for the
    // notes BEFORE it: until the first `$F5-$F7` arrives the track plays whatever program the bank's slot 0
    // holds, and slot 0 is Pulse12. That is the user's "Good Ol' Fellows ... the Triangle Channel ... is
    // playing a 12.5% pulse": FF3 song 9's triangle track sends its first timbre command at tick 24, so the
    // first notes of the line - and every note of a track that never sends one - came out as a 12.5% pulse
    // while the diagnostic showed the track's program as 64. Seeding at tick 0 makes the channel's own
    // voice the default and the first real timbre command still overrides it, because it lands later.
    if (event.tick != 0) continue;
    if (event.category != Category::Control) continue;
    const std::string_view mnemonic(event.mnemonic);
    if (mnemonic == "Instrument" || mnemonic == "EnvPattern") return;
  }
  Event seed = landedEvent(Category::Control, "Instrument", 0,
                           static_cast<std::uint8_t>(nesProgramNumber(voice, 0)), 0, 0);
  seed.operand = nesProgramNumber(voice, 0);
  track.events.insert(track.events.begin(), seed);
  ++tally.instrumentChanges;
}

void landTrack(const Ff1Track& source, Track& track, NesHubSong& out) {
  NesImportTally& tally = out.tally;

  // If a finite counted loop changes octave or tempo table inside its body without restoring it before
  // `bodyBegin` (e.g. FF1 Song 15 ch2 `0x96D7..0x96FD`), Pass 2's decoded notes in `source.notes` have
  // different keys or lengths than Pass 1's. Collapsing such a loop into `LoopStart`/`LoopUntil` would
  // replay Pass 1's keys on every pass; unrolling that specific counted loop preserves the exact hardware
  // pitches across all passes while keeping ordinary loops folded.
  std::map<std::uint16_t, std::vector<const Ff1Note*>> notesByOffset;
  for (const Ff1Note& note : source.notes) notesByOffset[note.offset].push_back(&note);
  std::map<std::uint16_t, std::size_t> noteTakeIndex;
  std::set<std::uint16_t> unrollLoopAtOffset;
  for (const Ff1LoopEdge& edge : source.loopEdges) {
    if (edge.infinite) continue;
    bool variesAcrossPasses = false;
    for (const auto& [off, vec] : notesByOffset) {
      if (off >= edge.bodyBegin && off < edge.atOffset && vec.size() > 1) {
        for (std::size_t i = 1; i < vec.size(); ++i) {
          if (vec[i]->key != vec[0]->key || vec[i]->lengthFrames != vec[0]->lengthFrames) {
            variesAcrossPasses = true;
            break;
          }
        }
      }
      if (variesAcrossPasses) break;
    }
    if (variesAcrossPasses) unrollLoopAtOffset.insert(edge.atOffset);
  }

  // Where each loop's `LoopStart` landed, so its closing command can point at it.
  std::map<std::uint16_t, std::uint32_t> loopStartIndex;
  std::map<std::uint16_t, const Ff1LoopEdge*> edgeByCommand;
  std::map<std::uint16_t, std::vector<const Ff1LoopEdge*>> edgesByBodyBegin;
  for (const Ff1LoopEdge& edge : source.loopEdges) {
    if (unrollLoopAtOffset.count(edge.atOffset) != 0) continue;
    edgeByCommand[edge.atOffset] = &edge;
    edgesByBodyBegin[edge.bodyBegin].push_back(&edge);
  }

  std::set<std::uint16_t> visited;
  std::int32_t tick = 0;  // MASTER ticks, single pass
  int tempoTable = 0;
  bool trackHasTempo = false;
  // FF1 HAS NO VOLUME OPCODE. The `$E0-$EF` envelope pattern IS the volume macro, and the `$F8` speed
  // says how fast it is traversed (docs/36 §4/§5), so the walker keeps the channel's current pair and
  // expands the curve over each note (see the note case). Without this an FF1 import is flat — the
  // user's "I'm not hearing any volume expression set for the macros".
  int currentEnvPattern = 0;
  int currentEnvSpeed = 0;
  // HOW MANY FRAMES SINCE THIS CHANNEL'S LAST NOTE-ON. The driver restarts the volume macro at every
  // NOTE and never at a rest (docs/36 §2.4), so the envelope position has to keep running across a rest
  // when the rest is landed as a tie - which is what a square's rest is (see the rest branch below).
  int framesIntoEnvelope = 0;

  for (const Ff1Event& entry : source.events) {
    const bool inUnrolledCountedLoop = std::any_of(
        source.loopEdges.begin(), source.loopEdges.end(), [&](const Ff1LoopEdge& e) {
          return unrollLoopAtOffset.count(e.atOffset) != 0 && entry.offset >= e.bodyBegin &&
                 entry.offset <= e.atOffset;
        });
    if (!inUnrolledCountedLoop) {
      if (!visited.insert(entry.offset).second) continue;  // a replay: the loop edge carries it
    } else {
      visited.insert(entry.offset);
      if (entry.opcode >= 0xD1 && entry.opcode < 0xD8 &&
          unrollLoopAtOffset.count(entry.offset) != 0) {
        continue;
      }
    }
    const std::uint8_t opcode = entry.opcode;

    // The volume macro's two halves, kept as the walk passes them (see the declaration above).
    if (opcode >= 0xE0 && opcode <= 0xEF) currentEnvPattern = static_cast<int>(opcode & 0x0F);
    if (opcode == 0xF8) currentEnvSpeed = static_cast<int>(entry.operand & 0x0F);

    // A loop's body may begin here, and the model's `LoopStart` has to precede the body.
    const auto begins = edgesByBodyBegin.find(entry.offset);
    if (begins != edgesByBodyBegin.end()) {
      for (const Ff1LoopEdge* edge : begins->second) {
        Event start = landedEvent(Category::Loop, "LoopStart", 0, 0, tick, 0);
        start.operandBytes = 0;  // the source's own byte for this edge is the `$Dn` at its END
        loopStartIndex[edge->atOffset] = static_cast<std::uint32_t>(track.events.size());
        track.events.push_back(start);
      }
    }

    if (opcode < 0xC0 || opcode < 0xD0) {
      if (opcode < 0xC0) {
        // NOTE (docs/36 §2.2): key and written span come from the decoder's note record.
        const auto found = notesByOffset.find(entry.offset);
        if (found == notesByOffset.end() || found->second.empty()) {
          out.tally.losses.push_back("a note event had no note record");
          continue;
        }
        std::size_t& takeIdx = noteTakeIndex[entry.offset];
        const Ff1Note& note = *found->second[std::min(takeIdx, found->second.size() - 1)];
        ++takeIdx;
        const std::int32_t span = masterTick(note.lengthFrames);
        Event event = landedEvent(Category::Note, "Note", opcode, note.lengthCode, tick, span);
        event.duration = span;  // a NES note sounds its whole written span (no driver cut)
        // CHANNEL 3 SOUNDS AN OCTAVE LOWER THAN THE SQUARES, and the written byte says the same thing on
        // both (docs/36 §4: "octave 0-5, C2-B7 for squares; triangle one octave lower"). The decoders
        // give every channel the squares' key, so the triangle has to be dropped an octave HERE or it
        // plays sharp. Measured against the hardware's own register stream (FF3 Battle 2, first 60 s):
        // pulse1 and pulse2 agree within 0-1 semitone, while the triangle's pitches sat +15 semitones
        // high because of exactly this.
        event.key = source.channel == Ff1Channel::Triangle ? note.key - 12 : note.key;
        // The source byte (in `raw[0]`, set by landedEvent) IS the pitch class and the length code;
        // this is the same value the FF7 decoder puts in `signedOperand` for its note opcodes.
        event.signedOperand = static_cast<std::int32_t>(opcode >> 4);
        // THE ENVELOPE PROGRAM IS FF1'S ONLY VOLUME, and the level that belongs at the note's own tick
        // now PRECEDES the note. The player's cue order inside a frame is NoteOff, NoteOn, Volume, so a
        // level emitted before the note-on IS the level the note keys on; emitted after it (as it was)
        // the note keyed on the PREVIOUS note's level and this one only took effect at the note's end.
        // Four defects were fixed to get here: the `speed > 0` guard dropped speed index 0 — the
        // FASTEST rate, `ff1EnvSpeeds()[0] = 0x80`; `framesPerStep` used the LUT index as if it were the
        // 8.3 rate (the law is `8 / ff1EnvSpeeds()[index]`); the operand was pre-scaled to 0..127 and
        // then clamped to 0..15 by the codec, collapsing every level >= 2 to 127; and the timing was
        // stamped by the codec's own cursor. The model's contract is the RAW 0..15 level.
        // The rest of the curve is the same expansion the FF2 landing now uses (one event per change,
        // `8 / rate` frames apart) and is the next change here — it needs this fixture's expectations
        // updated, since pattern 0 at rate 0x80 changes inside the note's first frames.
        // CHANNEL 3 IS A GATED CHANNEL: the 2A03 triangle has no volume register at all, so a volume
        // level or curve here is an effect the hardware cannot play (the user: "volume effects won't work
        // on channel 3, it's a gated channel"). docs/36 4 says FF1's envelope select is squares-only.
        const bool gatedTriangle = source.channel == Ff1Channel::Triangle;
        // ONE VOLUME EVENT PER MASTER TICK THE LEVEL ACTUALLY CHANGES ON, positioned at the tick it
        // belongs to. The driver advances the pattern by `ff1EnvSpeeds()[speed] / 8` positions per
        // FRAME (docs/36 §4), and a master tick is HALF a frame, so a fast pattern moves up to eight
        // positions between two ticks — finer than the sequence can express. What the stream CAN
        // express is the level at the start of each tick, and that is what is emitted: the note keys on
        // with the level at its own tick, and every later tick carries the level the hardware holds then.
        //
        // THIS USED TO TRUNCATE THE STEP TIMES, and that is the defect behind two of the user's reports.
        // The old code walked envelope STEPS and stamped each at
        // `tick + masterTick(static_cast<int>(step * 8 / rate))`: `static_cast<int>` threw the fraction
        // away, so at FF1 Ship's channel-2 speed (index 3 = $30 = 6 steps/frame) the first FIVE steps all
        // landed on the note's own tick. The curve $E2's 8,7,5,4,2,0 then arrived as one same-tick run
        // that ended at ZERO — and `nes_to_akao.cpp` sorts a track by tick and keeps same-tick order, so
        // every one of those `0xA8` sets preceded the note's bytes and the note KEYED ON SILENT. The
        // user's "the attacks of notes is missing", "the depth of the volume might be too deep" and
        // "the volumes still aren't 100%" are all this one arithmetic slip, measured on FF1 song 4's
        // second channel. A pattern that holds (rate 0) still emits its one held level.
        //
        // The level at the note's own tick PRECEDES the note, because that is what the note keys on.
        if (!gatedTriangle) {
          int lastVolume = -1;
          for (std::int32_t offset = 0; offset < span; offset += kNesTicksToMaster) {
            const int frameAt = static_cast<int>(offset / kNesTicksToMaster);
            const int volume = ff1EnvelopeVolumeAt(currentEnvPattern, currentEnvSpeed, frameAt);
            if (volume == lastVolume) continue;
            lastVolume = volume;
            track.events.push_back(landedEvent(Category::Control, "Volume", 0xA3,
                                               static_cast<std::uint8_t>(volume), tick + offset, 0));
            ++tally.volumeChanges;
          }
        }
        track.events.push_back(event);
        ++tally.notes;
        if (note.key < 0) ++tally.buggedOctaveNotes;
        // A NOTE-ON RESTARTS THE MACRO (`Music_ApplyLength` zeroes `ch_envpos`), and the note's own
        // frames are now behind the envelope position for whatever follows it.
        framesIntoEnvelope = gatedTriangle ? 0 : note.lengthFrames;
        tick += span;
        continue;
      }
      // REST: the duration is the length table's entry for this code (docs/36 §2.2).
      const int restFrames = framesForLength(tempoTable, opcode & 0x0F);
      const std::int32_t span = masterTick(restFrames);
      // A REST CANNOT SILENCE AN FF1 SQUARE, AND THIS USED TO. docs/36 §2.4: `Music_Rest` silences ONLY
      // the triangle (`STA CHAN_TRI + ch_freq+1` with $FF) because "rests are really only rests for the
      // triangle, and are more like 'sustain note' for the squares"; `Music_ApplyLength_Rest` is the
      // note path with the envelope restart REMOVED, so the square keeps its pitch and its volume macro
      // steps on through the rest. Emitting an AKAO `Rest` cut the tone dead.
      //
      // MEASURED (docs/67 §12.4 #3, `nes_volume_audit --corpus`): 507 square rests across the corpus,
      // 49.5 s during which the hardware still sounds, 24.7 s of it at full level - Ship 3.63 s, song 9
      // 10.4 s. That is the user's "things like trills (really fast notes) ... are not correct": a
      // note/rest alternation IS how this engine writes a repeated figure, and the import turned it into
      // staccato.
      //
      // THE FIX IS TO EXTEND THE NOTE THAT IS SOUNDING, not to insert a tie event: the rest's span is
      // added to the last note's own duration, so the note byte simply covers it (the codec writes the
      // extra as ties inside the same note), and the envelope curve continues across it from the
      // position the driver would be at. A separate tie EVENT would be equivalent in the driver - but
      // not in the encoder: a note whose span the delta table cannot spell exactly (18 ticks = 16 + 2)
      // leaves a two-tick hole before the next event, and `insertTimingFiller` fills an unowned gap
      // with a REST, which cuts the very note the tie was meant to sustain. That is how the first
      // version of this fix still lost 20 notes in `tests/nes_notes.cpp` (export span 16 against a
      // model 140). Extending the note moves the leftover to the note's END, where a filler rest is
      // silent by construction.
      const bool gatedTriangleRest = source.channel == Ff1Channel::Triangle;
      if (gatedTriangleRest) {
        Event event = landedEvent(Category::Rest, "Rest", opcode, opcode & 0x0F, tick, span);
        event.duration = span;
        track.events.push_back(event);
        ++tally.rests;
      } else {
        // THE NOTE KEEPS SOUNDING: its span is extended by the rest's, so the note byte simply covers the
        // rest. Nothing else is emitted.
        //
        // THE ENVELOPE CURVE OVER THE REST IS DELIBERATELY NOT EMITTED, and the reason is a limit of the
        // model rather than of the hardware: the codec writes a note as ONE byte (plus ties) and its
        // cursor then stands at the note's end, so a control the hub places INSIDE an extended note is
        // "behind the cursor" and the codec drags it to the note's end (`std::max(tick, event.tick)` in
        // its Volume branch). Measured on FF1 Ship: emitting the curve over the rest took that song's
        // round-trip peak error from 4 to 65 units. Holding the last level through the rest is the
        // approximate that is worth having until the codec can split a note at its interior controls:
        // the level may sit still where the hardware would step, but the channel no longer goes SILENT,
        // which was 24.7 s of missing audio across the corpus (docs/67 §12.4 #3).
        Event* sounding = nullptr;
        bool loopIntervened = false;
        for (auto it = track.events.rbegin(); it != track.events.rend(); ++it) {
          if (it->category == Category::Loop || it->category == Category::Jump) {
            loopIntervened = true;
          }
          if (it->category == Category::Note) {
            sounding = &*it;
            break;
          }
        }
        if (sounding != nullptr && !loopIntervened) {
          sounding->duration += span;
          sounding->deltaTime += span;
          ++tally.squareRestsAsTies;
          if (akseq::base::debugEnvSet("AKSEQ_NES_REST_DEBUG")) {
            std::printf("hub square rest: tick %d span %d -> note now %d long\n",
                        static_cast<int>(tick), static_cast<int>(span),
                        static_cast<int>(sounding->duration));
          }
        } else if (sounding != nullptr && loopIntervened) {
          // A loop boundary (`LoopStart`/`LoopUntil`) sits between the sounding note and this square rest:
          // extending the note across the boundary would shift the loop marker in `nesToAkao`. Emitting a
          // `Tie` at `tick` keeps the loop boundary at `tick` while sustaining the sounding note.
          Event tie = landedEvent(Category::Tie, "Tie", opcode, opcode & 0x0F, tick, span);
          tie.duration = span;
          track.events.push_back(tie);
          ++tally.squareRestsAsTies;
        } else {
          // No note has sounded on this square channel yet (e.g. Prelude's canon offset on Square 2,
          // Overworld's pickup rest on Squares 1 & 2, Ship's opening rest on Square 2). Emit an actual
          // `Rest` so `nesToAkao` advances the channel's tick cursor instead of starting early at tick 0.
          Event rest = landedEvent(Category::Rest, "Rest", opcode, opcode & 0x0F, tick, span);
          rest.duration = span;
          track.events.push_back(rest);
          ++tally.rests;
        }
      }
      framesIntoEnvelope += restFrames;
      tick += span;
      continue;
    }

    if (opcode < 0xD8) {
      // LOOP COMMAND: the body's end. The model's own vocabulary carries it, with the play count
      // NORMALIZED (`$Dn` means n+1 plays, docs/36 §2.3) and the destination as the `LoopStart`'s
      // event index.
      const auto edge = edgeByCommand.find(entry.offset);
      // COUNT 0 IS FOREVER, NOT "PLAY 255 TIMES". An AKAO `0xC9` with operand 0 is the UNBOUNDED loop -
      // the FF7 songs' own convention - and the player's timeline expands a non-zero count into that many
      // extra passes. A count-0 `LoopUntil` therefore made FF2 song 4's tidy 3,144-tick sequence expand to
      // ~800,000 ticks: a 157-minute transport, a piano roll bleeding off screen, and the user's report
      // "some songs are mass looping to a point where the notation is bleeding off screen". The COUNT
      // decides, not only the opcode.
      const bool infinite = opcode == 0xD0;
      std::uint32_t target = 0;
      int plays = 0;
      if (edge != edgeByCommand.end()) {
        const auto start = loopStartIndex.find(edge->second->atOffset);
        if (start != loopStartIndex.end()) target = start->second;
        plays = edge->second->plays;
      } else {
        tally.losses.push_back("a loop command had no decoded edge");
      }
      // `plays == 0` is the unbounded loop (see above); `$D0` is the driver's own infinite opcode.
      const bool unbounded = infinite || plays == 0;
      Event event = unbounded
                        ? landedEvent(Category::Jump, "LoopForever", opcode, 0, tick, 0)
                        : landedEvent(Category::Loop, "LoopUntil", opcode,
                                      static_cast<std::uint8_t>(std::min(plays, 255)), tick, 0);
      event.target = target;
      track.events.push_back(event);
      track.loops = true;
      if (unbounded) {
        ++tally.infiniteLoops;
        track.loopPoint = target;
      } else {
        ++tally.countableLoops;
        tally.loopPlays += plays;
        track.loopPoint = target;
        track.loopEnd = static_cast<std::uint32_t>(track.events.size() - 1);
      }
      continue;
    }

    if (opcode < 0xE0) {
      // OCTAVE `$D8-$DF`: the driver masks `$07`, so `$DC-$DF` are the bugged selects (docs/36
      // §2.2, "produce garbage frequencies") — the notes they produce are the key = -1 ones.
      const int octave = opcode - 0xD8;
      Event event = landedEvent(
          Category::Control, octave > kFf1OctaveCount - 1 ? "OctaveBugged" : "Octave", opcode,
          static_cast<std::uint8_t>(octave), tick, 0);
      track.events.push_back(event);
      ++tally.octaveChanges;
      continue;
    }

    if (opcode < 0xF0) {
      // INSTRUMENT: the `$E0-$EF` envelope pattern (docs/36 §4). The operand is a PROGRAM NUMBER on
      // the bank's contract (nes_bank.h), because this engine has no duty command — square 1 is
      // fixed at 25% and square 2 at 12.5% (docs/36 §4), which the channel identity carries.
      //
      // THE INSTRUMENT INDEX IS ALWAYS 0, BECAUSE THE ENVELOPE IS NOT PART OF THE VOICE. This used to
      // emit `nesProgramNumber(voice, opcode & 0x0F)` — the envelope pattern number OR'd into the
      // instrument slot — and in replace mode that happened to work, because `buildNesBankForImport`
      // maps all sixteen slots of a voice onto that voice's one articulation. But the two things that
      // are keyed by the program number are keyed by `nesProgramNumber(voice, 0)`:
      //
      //   * the MAPPER's `programMap` (`ui/shell.cpp` builds it from `nesProgramNumber(rows[i]->voice, 0)`)
      //     — so a mapped import missed the map for every pattern below 16 and handed the FF7 bank the
      //     NES program number as an articulation index: the wrong FF7 instrument entirely.
      //   * the FF123 default TRANSPOSE table (`nesImportDefaultsFor`), whose keys are the same
      //     voice*16 numbers — so a mapped FF1 pulse got NO octave correction and played an octave high.
      //
      // Envelope pattern 0 was the one case that worked, which is why a few songs sounded right.
      // MEASURED on FF1 Overworld (song 3): sq1 emitted program 28 (Pulse25*16 + 12), sq2 14
      // (Pulse12*16 + 14) and the triangle 76 (Triangle*16 + 12). All three were off the map.
      const NesVoiceIndex voice = source.channel == Ff1Channel::Square1
                                      ? NesVoiceIndex::Pulse25
                                      : (source.channel == Ff1Channel::Square2 ? NesVoiceIndex::Pulse12
                                                                               : NesVoiceIndex::Triangle);
      Event event = landedEvent(Category::Control, "EnvPattern", opcode,
                                static_cast<std::uint8_t>(nesProgramNumber(voice, 0)), tick, 0);
      track.events.push_back(event);
      ++tally.instrumentChanges;
      continue;
    }

    if (opcode == 0xFF) {
      Event event = landedEvent(Category::End, "End", opcode, 0, tick, 0);
      event.operandBytes = 0;
      track.events.push_back(event);
      track.reachedEnd = true;
      break;
    }

    if (opcode == 0xF8) {
      // ENVELOPE SPEED (docs/36 §4): the source's own operand byte.
      Event event = landedEvent(Category::Control, "EnvSpeed", opcode, entry.operand, tick, 0);
      track.events.push_back(event);
      ++tally.instrumentChanges;
      continue;
    }

    if (opcode >= 0xF9) {
      // TEMPO `$F9-$FE`: per channel in this engine, kept per track in the model (docs/40 §3 item
      // 3). The master stores the tempo code, not a narrowed BPM.
      tempoTable = (opcode - 0x09) & 0x0F;
      trackHasTempo = true;
      Event event = landedEvent(Category::Tempo, "TempoTable", opcode,
                                static_cast<std::uint8_t>(tempoTable), tick, 0);
      track.events.push_back(event);
      ++tally.tempoChanges;
      continue;
    }

    // $F0-$F7: "does absolutly nothing" (the disassembly's own words). Kept as an event so the
    // import is a faithful transcription, and counted so nobody mistakes the driver's own dead
    // bytes for expressiveness.
    Event event = landedEvent(Category::Control, "Nop", opcode, 0, tick, 0);
    track.events.push_back(event);
    ++tally.nopCommands;
  }

  track.endTick = tick;
  // NOTE: FF1 needs no seed here — its `$E0-$EF` envelope is MANDATORY in the driver (docs/36 §4),
  // so every FF1 stream names its voice with an `EnvPattern` event, which this helper counts.
  if (trackHasTempo) ++tally.perTrackTempos;
  if (!source.reachedEnd && !source.loopsForever) {
    tally.losses.push_back("a track neither ended nor looped");
  }
}

}  // namespace

// --- FF2 (docs/37) ----------------------------------------------------------
//
// Three differences from FF1 drive this landing, and each is visible in the code below:
//
//   * a TIE extends the note it follows (`$D0-$DF`, docs/37 §2.2), and the decoder has already added
//     the tie's ticks to that note's `lengthTicks` — so the tie is COUNTED, not transcribed twice;
//   * the tempo is a real BPM (`$E0 tt`, BPM = 2 * tt) and the accumulator is song-global, so the
//     master stores the derived BPM on the event and keeps the source operand in `raw`;
//   * a loop arms its counter BEFORE its body (`$F7 nn` / `$F8-$FB`), the opposite end of the body
//     from FF1's trailing `$Dn`, so `LoopStart` lands at the arming command and the count is the
//     play count directly (FF2 has no n+1 rule).
namespace {

std::int32_t ff2DurationOf(int lengthCode) {
  const auto table = ff2Durations();
  const std::size_t index = static_cast<std::size_t>(lengthCode);
  return index < table.size() ? static_cast<std::int32_t>(table[index]) : 0;
}

void landFf2Track(const Ff2Track& source, Track& track, NesHubSong& out) {
  NesImportTally& tally = out.tally;

  std::map<std::uint16_t, const Ff2Note*> noteByOffset;
  for (const Ff2Note& note : source.notes) noteByOffset[note.offset] = &note;

  // EVERY EVENT IS LANDED IN WALK ORDER, AND NOTHING IS DEDUPLICATED. The previous landing dropped
  // every repeat of a source offset on the assumption that a repeat is a loop replay the emitted
  // `LoopStart`/`LoopUntil` edges would reproduce. That assumption is FALSE for FF2, and it was the
  // desync the user hears:
  //
  //  * `$FD` is the ODD-PASS BREAK — the second pass of a phrase leaves it early (song 19's channel 0
  //    plays body1, then body2, then body1 again and breaks to the tail). The passes therefore contain
  //    DIFFERENT music even though they start at the same offsets, and AKAO's loop vocabulary (a
  //    `0xC9` at the END of a body) cannot express a mid-body early exit at all.
  //  * Landing an FF2 phrase as `LoopStart` + one deduplicated pass + `LoopUntil` produced TWO `0xC9`s
  //    for one phrase (one from the `$FD`, one from the `$FC`) and lost the broken pass — which is
  //    exactly "some don't get interrupted, some loop when they're not".
  //
  // The decoder's walk already IS the music: it unrolls a counted loop exactly as often as the driver
  // plays it, and applies `$FD`'s parity on the pass the driver does. So the landing reproduces the
  // walk literally, and expresses only the SONG's outer cycle as a loop (a `$FE` closing onto a state
  // the driver has already been in) — the one loop AKAO's 0xC8/0xC9 can represent faithfully.
  std::map<std::uint16_t, std::uint32_t> landedIndexByOffset;
  std::int32_t tick = 0;
  std::uint32_t loopBodyIndex = 0;
  bool loopBodyPlaced = false;
  // The channel volume the `$E1-$EF` writes have left in force. It is the BASE of the volume
  // envelope's curve (`floor(channelVolume * value / 15)`, docs/37 §3.1), so the expansion needs the
  // value at each note, not the track's final one.
  int channelVolumeNow = source.channelVolume;
  // The most recent `$F6`'s volume envelope: the curve a note-on restarts (`docs/37 §3.1`: the
  // envelope's position resets at every note).
  Ff2VolumeEnvelope volumeEnvelopeNow = source.instrument.volume;
  // THE MOST RECENT `$F6`'s PITCH ENVELOPE, kept the same way and for the same reason: the driver
  // restarts its position at every note-on, so the slide a note owes depends on how long THAT note is.
  // The vibrato shape rides on the arm event (see the `$F6` branch); the slide is landed per note.
  PitchEnvelopeSteps pitchEnvelopeNow;
  // Where the song's outer cycle returns to, so its `LoopStart` can precede that body.
  const bool hasCycle = source.loopsForever;
  const std::uint16_t cycleBodyOffset = source.loopDest;

  for (const Ff2Event& entry : source.events) {
    // The song's outer loop starts here: the model's `LoopStart` must precede the body, and the
    // cycle's destination is an ordinary music byte (not a loop command), so it is found by offset.
    if (hasCycle && !loopBodyPlaced && entry.offset == cycleBodyOffset) {
      Event start = landedEvent(Category::Loop, "LoopStart", 0, 0, tick, 0);
      start.operandBytes = 0;
      track.events.push_back(start);
      loopBodyIndex = static_cast<std::uint32_t>(track.events.size() - 1);
      loopBodyPlaced = true;
      track.loops = true;
    }
    const std::uint8_t opcode = entry.opcode;
    const std::uint32_t landedIndex = static_cast<std::uint32_t>(track.events.size());

    if (opcode < 0xC0) {
      const auto found = noteByOffset.find(entry.offset);
      if (found == noteByOffset.end()) {
        tally.losses.push_back("an FF2 note event had no note record");
        continue;
      }
      const Ff2Note& note = *found->second;
      const std::int32_t span = masterTick(note.lengthTicks);  // ties are already inside it
      const std::int32_t noteTick = tick;
      Event event = landedEvent(Category::Note, "Note", opcode, note.lengthCode, tick, span);
      event.duration = span;
      // Channel 3 is an octave below the squares for the same written octave — see the FF1 note above.
      event.key = source.channel == Ff2Channel::Triangle ? note.key - 12 : note.key;
      event.signedOperand = static_cast<std::int32_t>(opcode >> 4);

      // THE VOLUME ENVELOPE IS THE MACRO. FF2's `$E1-$EF` write sets only the channel's BASE level,
      // and docs/37 §2.3 says the hardware IGNORES it while a volume envelope is selected; the audible
      // volume is `floor(channelVolume * value / 15)` (§3.1) and the curve restarts at every note-on.
      // Before this NOTHING about the envelope reached the target — the user's "the volume register
      // macros ... are all being ignored".
      //
      // The whole curve is scheduled now, and it can be, because `nes_to_akao.cpp` breaks a sounding
      // note into pieces at each `Volume` tick (see `controlTicks` there). TWO TIMESCALES: the steps are
      // counted in FRAMES while notes are counted in tempo-scaled ticks (docs/37 §2.4), so a step's tick
      // offset is `waitFrames * tempoOperand / 75` in source ticks, then to master. Only CHANGES become
      // events, so a tremolo written out longhand (`$BE87`'s 15:3 / 12:3) does not become one per frame.
      //
      // THE FIRST CHANGE IS PUSHED BEFORE THE NOTE EVENT. A change whose tick equals the note's own
      // tick is not a boundary the codec can split at, and the player's cue order inside a frame is
      // NoteOff, NoteOn, Volume — so putting it first makes the note key on and THEN take its attack
      // level, instead of leaving that level at the previous note's end.
      std::vector<std::pair<std::int32_t, int>> curve;
      if (!volumeEnvelopeNow.steps.empty() && span > 0) {
        const int tempo = source.tempoOperand > 0 ? source.tempoOperand : 75;
        std::int32_t frames = 0;
        int lastVolume = -1;
        for (const Ff2VolumeEnvelope::Step& step : volumeEnvelopeNow.steps) {
          const std::int32_t at = noteTick + masterTick(frames * tempo / 75);
          if (at >= noteTick + span) break;
          const int volume = (channelVolumeNow * static_cast<int>(step.value)) / 15;
          if (volume != lastVolume) {
            // Same tick as a change already scheduled: the later value wins.
            if (!curve.empty() && curve.back().first == at) {
              curve.back().second = volume;
            } else {
              curve.push_back({at, volume});
            }
            lastVolume = volume;
          }
          if (step.waitFrames == 0) break;  // a zero wait would repeat for ever
          frames += step.waitFrames;
        }
      }
      std::size_t nextChange = 0;
      // CHANNEL 3 IS GATED (see the FF1 note): the triangle gets no volume events at all.
      const bool ff2GatedTriangle = source.channel == Ff2Channel::Triangle;
      if (!ff2GatedTriangle && !curve.empty() && curve.front().first <= noteTick) {
        track.events.push_back(landedEvent(Category::Control, "Volume", 0xA3,
                                           static_cast<std::uint8_t>(curve.front().second), noteTick, 0));
        ++tally.volumeChanges;
        nextChange = 1;
      }
      // THE PITCH SLIDE THIS NOTE OWES, pushed BEFORE the note bytes: the codec's cursor is then still
      // on the note's own tick, and a slide at a note's own tick belongs to that note (the previous
      // note's span ends exactly there, so the piano roll gives it to the note that starts).
      const double ff2Bpm = ff2TempoToBpm(source.tempoOperand > 0 ? source.tempoOperand : 75);
      landPitchSlides(pitchEnvelopeNow, event.key, span, ff2Bpm, noteTick, track.events, tally);
      track.events.push_back(event);
      ++tally.notes;
      for (; !ff2GatedTriangle && nextChange < curve.size(); ++nextChange) {
        track.events.push_back(landedEvent(Category::Control, "Volume", 0xA3,
                                           static_cast<std::uint8_t>(curve[nextChange].second),
                                           curve[nextChange].first, 0));
        ++tally.volumeChanges;
      }
      tick += span;
      continue;
    }

    if (opcode < 0xD0) {
      const std::int32_t span = masterTick(ff2DurationOf(opcode & 0x0F));
      Event event = landedEvent(Category::Rest, "Rest", opcode, opcode & 0x0F, tick, span);
      event.duration = span;
      track.events.push_back(event);
      ++tally.rests;
      tick += span;
      continue;
    }

    if (opcode < 0xE0) {
      // TIE: the decoder has ALREADY added these ticks to the sounding note's `lengthTicks` and to
      // its own tick cursor, so the master must not add them a second time — the tie is counted as
      // a source fact, and its span is inside the note's.
      ++tally.tiesFolded;
      continue;
    }

    if (opcode == 0xE0) {
      // TEMPO: BPM = 2 * operand (docs/37 §2.4). The master stores the BPM it will play at and the
      // source's own operand byte in `raw`.
      const int bpm = 2 * static_cast<int>(entry.operand);
      Event event = landedEvent(Category::Tempo, "TempoBpm", opcode, entry.operand, tick, 0);
      event.operand = bpm;
      event.raw[1] = entry.operand;
      event.operandBytes = 2;
      track.events.push_back(event);
      ++tally.tempoChanges;
      continue;
    }

    if (opcode < 0xF0) {
      // CHANNEL 3 IS GATED: the 2A03 triangle has no volume register, so the driver's channel volume is
      // not an effect it can play. Consume the opcode and emit nothing.
      if (source.channel == Ff2Channel::Triangle) continue;
      // VOLUME `$E1-$EF`: the opcode carries the level (docs/37 §2.3, no +1).
      Event event = landedEvent(Category::Control, "Volume", opcode,
                                static_cast<std::uint8_t>(opcode - 0xE0), tick, 0);
      track.events.push_back(event);
      // The BASE the volume envelope scales (`floor(channelVolume * value / 15)`, docs/37 §3.1),
      // kept for the notes that follow it.
      channelVolumeNow = opcode - 0xE0;
      ++tally.volumeChanges;
      continue;
    }

    if (opcode < 0xF6) {
      Event event = landedEvent(Category::Control, "Octave", opcode,
                                static_cast<std::uint8_t>(opcode - 0xF0), tick, 0);
      track.events.push_back(event);
      ++tally.octaveChanges;
      continue;
    }

    if (opcode == 0xF6) {
      // INSTRUMENT `$F6`: the ctrl template and the two envelope ADDRESSES (docs/37 §2.3). Both
      // addresses fit the model's own fields, so nothing about them is approximated — and the
      // operand is the PROGRAM NUMBER the ctrl's own duty bits select (bits 6-7).
      const int dutyBits = (static_cast<int>(entry.instrument.ctrl) >> 6) & 0x03;
      const NesVoiceIndex voice =
          source.channel == Ff2Channel::Triangle
              ? NesVoiceIndex::Triangle
              : (dutyBits == 0   ? NesVoiceIndex::Pulse12
                 : dutyBits == 1 ? NesVoiceIndex::Pulse25
                 : dutyBits == 2 ? NesVoiceIndex::Pulse50
                                 : NesVoiceIndex::Pulse75);
      Event event = landedEvent(Category::Control, "Instrument", opcode,
                                static_cast<std::uint8_t>(nesProgramNumber(voice, 0)), tick, 0);
      event.operand = nesProgramNumber(voice, 0);
      event.target = entry.instrument.pitchEnvelope;
      // The volume envelope's ADDRESS still has to be carried: `operand` is the program now, and
      // `target` is the pitch envelope, so it goes in the one spare int32 this model has.
      event.signedOperand = static_cast<std::int32_t>(entry.instrument.volumeEnvelope);
      event.raw[1] = entry.instrument.ctrl;
      event.operandBytes = 2;
      // FF2'S VIBRATO IS THIS EVENT'S PITCH ENVELOPE, and until now it died here: the `$F6` landing
      // copied the address into `target` and stopped, the codec had no case for it, and the user's
      // "the pitch envelopes are ignored" was literally true of the emitted sequence. The steps are
      // decoded in the walker (nes_ff2.cpp), so the SHAPE travels on the arm event and the codec's
      // `0xB4` emission is a plain read.
      if (entry.instrument.pitch.present && !entry.instrument.pitch.steps.empty()) {
        const int tempo = source.tempoOperand > 0 ? source.tempoOperand : 75;
        pitchEnvelopeNow = pitchStepsFromFf2(entry.instrument.pitch);
        event.vibrato = vibratoFromPitchSteps(pitchEnvelopeNow, ff2TempoToBpm(tempo));
        // ONLY A SHAPE THAT TURNS AROUND IS AN LFO. A one-way envelope (`$BEC4`, `$BEF9`, `$BEFB`,
        // `$BEFD`) armed as `0xB4` free-runs a square where the hardware moved once — the slide it
        // really is lands per note instead, via `landPitchSlide`.
        event.hasVibrato = pitchEnvelopeIsVibrato(pitchEnvelopeNow);
      } else {
        // `$F6` with `$FFFF`: the channel's pitch envelope is OFF from here on, so no note after it
        // owes a slide.
        pitchEnvelopeNow = PitchEnvelopeSteps{};
      }
      track.events.push_back(event);
      // The envelope the notes that follow will restart (docs/37 §3.1). The ADDRESS still travels in
      // `signedOperand` for readers that want the source fact; the STEPS are what make it audible.
      volumeEnvelopeNow = entry.instrument.volume;
      ++tally.instrumentChanges;
      continue;
    }

    if (opcode < 0xFC) {
      // LOOP BEGIN `$F7 nn` / `$F8-$FB`: COUNTED, and ALREADY UNROLLED by the walk — the body that
      // follows appears in this event list as many times as the driver plays it. Emitting a
      // `LoopStart` here would ask AKAO to repeat a body that is already present, doubling it. Only
      // the tally records the source's counter, so nothing is silently dropped from the report.
      ++tally.countableLoops;
      tally.loopPlays += opcode == 0xF7 ? static_cast<int>(entry.operand)
                                        : static_cast<int>(opcode - 0xF6);
      landedIndexByOffset[entry.offset] = landedIndex;
      continue;
    }

    if (opcode == 0xFC || opcode == 0xFD) {
      // LOOP END / ODD BREAK: the walk already took the branch — and on an `$FD` pass it LEFT the
      // phrase early, which is why the passes are unrolled above. A source fact with nothing left to
      // schedule.
      continue;
    }

    if (opcode == 0xFE) {
      // GOTO `$FE`. Every intermediate goto is already reflected in the walk order (the decoder
      // followed it), so it emits nothing — EXCEPT the one that closed the song's cycle, which
      // becomes the model's own unbounded loop. `LoopForever` is encoded as `0xC9` operand 0
      // (256 passes), AKAO's only way to say "for ever".
      if (!source.loopsForever) continue;
      Event event = landedEvent(Category::Jump, "LoopForever", opcode, 0, tick, 0);
      event.target = loopBodyIndex;
      track.events.push_back(event);
      ++tally.infiniteLoops;
      track.loops = true;
      track.loopPoint = loopBodyIndex;
      track.loopEnd = static_cast<std::uint32_t>(track.events.size() - 1);
      landedIndexByOffset[entry.offset] = landedIndex;
      continue;
    }

    Event event = landedEvent(Category::End, "End", opcode, 0, tick, 0);
    event.operandBytes = 0;
    track.events.push_back(event);
    landedIndexByOffset[entry.offset] = landedIndex;
    track.reachedEnd = true;
    // FF2 §1 IS A SEQUENCE-LEVEL FEATURE THIS IMPORT STILL CANNOT EXPRESS, and the loss is recorded
    // where it happens rather than left implicit: docs/37 §2.3 says `$FF` is "end of the whole track"
    // — the FIRST channel to reach it stops everything and the interrupted (looping) track RESUMES
    // from the position it was at. A single-track import has no way to schedule that resume, so each
    // channel is walked to its own `$FF` and a fanfare that interrupted a battle theme in the game
    // simply ends here. This is the part of the user's "some don't get interrupted" that is a MODEL
    // gap, not a decode bug (the decode is exact — see the cycle rule in docs/37 §8).
    tally.losses.push_back(
        "an FF2 track reached $FF: the hardware stops the whole sequence and resumes the interrupted "
        "track (docs/37 1), which a one-track-at-a-time import cannot schedule");
    break;
  }

  if (hasCycle && !loopBodyPlaced) {
    tally.losses.push_back("an FF2 song cycle did not land its loop body (the cycle's destination "
                           "offset was never landed as an event)");
  }

  track.endTick = tick;
  // The channel identity is the fallback voice. FF2 song 18's triangle stream carries NO `$F6` at
  // all, so without this seed its track landed with no instrument event, the player resolved program
  // 0 and the triangle played as a 12.5% pulse — the user's "channel 3 doesn't sound like a
  // triangle". A real `$F6` still overrides it.
  seedChannelVoiceIfUnnamed(track,
                            source.channel == Ff2Channel::Triangle ? NesVoiceIndex::Triangle
                                                                   : NesVoiceIndex::Pulse12,
                            tally);
  if (!source.reachedEnd && !source.loopsForever) {
    tally.losses.push_back("a track neither ended nor looped");
  }
}

}  // namespace

// --- FF3 (docs/38) ----------------------------------------------------------
//
// Five channels, and the two that no AKAO source has: NOISE and the KICK.
//
//   * NOISE LANDS AS A FLAG, NOT AS A TRACK KIND (the user's design, docs/40 §3 item 1): the notes
//     land on the channel's placeholder program like any others, and a `Control` `NoiseOn` event
//     carrying the period code precedes the first noise note — re-emitted whenever the key (the
//     period) changes, because that is what the effects lane has to draw — with `NoiseOff` where
//     the channel stops sounding. Each target maps the period its own way (SNES `DF`, FF7 `0xAC`).
//   * THE KICK LANDS AS A PERCUSSION VOICE (`Track::voiceKind`): its notes are events, so their
//     `key` is -1 (the model's "not a note") and their mnemonic says what they are. The sound is
//     the synthesis model's business (Phase 2's `synthesizeNesKick`), not a sample pointer's.
//   * TWO LOOP LEVELS: `$FB` arms a level, `$FC` closes the innermost one, `$FD` is the odd-pass
//     break (docs/39 §6.2's own edge kind, and docs/40 §3 item 4), `$FE` a branch.
namespace {

std::int32_t ff3DurationOf(int lengthCode) {
  const auto table = ff3Durations();
  const std::size_t index = static_cast<std::size_t>(lengthCode);
  return index < table.size() ? static_cast<std::int32_t>(table[index]) : 0;
}

void landFf3Track(const Ff3Track& source, Track& track, NesHubSong& out,
                   const std::vector<Ff3AsrEnvelope>* envelopes,
                   const std::vector<Ff3PitchEnvelope>* pitchEnvelopes) {
  // THE VOLUME ENVELOPE THIS TRACK SELECTED, if any: `$F5-$F7`'s low nibble. The driver advances one step
  // per MUSIC TICK (ff3j.asm: the per-channel loop at 36/8B8A calls "update channel envelopes" inside
  // `$81E6` "update channel script"), and our tick conversion already knows what a tick is, so a step is
  // `masterTick(1)` apart. The release run is placed at the note's three-quarter point (docs/38).
  int volumeEnvelope = -1;
  // THE PITCH ENVELOPE THIS TRACK SELECTED, decoded, with the same per-note restart the volume envelope
  // has: the driver starts both at every note-on, so the slide a note owes depends on that note's length.
  PitchEnvelopeSteps pitchEnvelopeNow;
  // THE HARDWARE SWEEP IN FORCE (`$F8`), as the channel state it is: it stays on until another `$F8`
  // writes the register again, and every note that follows glides while it is on. FF3 alone reaches the
  // sweep unit; FF1 force-disables it and FF2 has no command for it (`landSweepSlide` carries the
  // evidence).
  int sweepByteNow = 0;
  // THE TEMPO THIS CHANNEL'S STREAM SETS, because the envelope's step interval is a FRAME, and a frame
  // is a tempo-dependent number of ticks: `ff3EnvelopeStepTicks` (nes_ff3.h) derives it. FF3's `$E0` IS
  // the BPM, and the decoder's default is the frame law's own reference tempo.
  double streamTempo = source.tempo > 0 ? static_cast<double>(source.tempo) : 150.0;
  // THE CHANNEL VOLUME IN FORCE AT EACH NOTE, which is NOT the value the track ends with.
  //
  // `$E1-$EE` is a MULTIPLIER on the envelope's level, not a level of its own: the driver's own mixing
  // table is `floor(channelVolume * level / 15)` (docs/38 §4, verified 256/256 in docs/67 §4). So every
  // note's curve has to be scaled by the channel volume that is current WHEN THE NOTE STARTS, and a
  // `$E1-$EE` write between two notes must change that multiplier rather than push an absolute level.
  //
  // THE DEFECT THIS FIXES is the user's Lute of Noah report - "playing for a single frame louder than the
  // rest but then super quiet for the rest of each note". That song writes `$E4` (channel volume 4) at the
  // start and its envelope then runs at 18..25 of 127; the landing ALSO emitted the `$E4` as an absolute
  // `A8 59`, and because same-tick order puts a control before the note, the note keyed on at 59 and every
  // expression fade after it ramped down from there. Loud for one frame, quiet for the rest, exactly as
  // reported. When an envelope IS selected the write therefore emits NOTHING (the scaling carries it); a
  // channel with no envelope has nothing else to drive it, so its write still lands as an absolute level.
  int channelVolumeNow = 15;
  NesImportTally& tally = out.tally;
  const bool noiseChannel = source.channel == Ff3Channel::Noise;
  const bool kickChannel = source.channel == Ff3Channel::Kick;
  if (kickChannel) track.voiceKind = akseq::codec::akao::VoiceKind::Percussion;

  std::map<std::uint16_t, const Ff3LoopEdge*> edgeByCommand;
  for (const Ff3LoopEdge& edge : source.loopEdges) edgeByCommand[edge.atOffset] = &edge;
  std::map<std::uint16_t, const Ff3Note*> noteByOffset;
  for (const Ff3Note& note : source.notes) noteByOffset[note.offset] = &note;

  std::map<std::uint16_t, std::uint32_t> landedIndexByOffset;
  std::int32_t tick = 0;
  // NO OFFSET DEDUP, for the reason FF2's landing lost its own (see the long note above): the walk IS the
  // music — counted loops unrolled exactly as the driver plays them, a `$FD` volta breaking on the pass
  // the driver breaks it — and only the SONG's outer cycle becomes a loop edge. FF3's five tracks used to
  // end at five different ticks precisely because this dedup collapsed each channel differently.
  std::uint32_t loopBodyIndex = 0;
  bool loopBodyPlaced = false;
  const bool hasCycle = source.loopsForever;
  const std::uint16_t cycleBodyOffset = source.loopDest;
  int lastNoiseKey = -1;
  bool noiseOn = false;
  // PER-ENVELOPE NOTE TIME, for the one channel whose volume has to leave the sequence: FF3's noise
  // channel is shaped by the driver's ASR envelope, and the user's instruction is that it belongs in the
  // articulation's ADSR rather than in a run of `Volume` events. A channel may switch envelopes mid-song,
  // so the winner is the one it spends the most note time on - measured here, chosen by the caller.
  std::map<int, std::int32_t> envelopeSpanTicks;

  // THE NOISE AND KICK CHANNELS MUST NAME THEIR OWN VOICE, because neither ever sends the `$F5-$F7`
  // timbre command that the branch below uses to name a voice. Without this seed both tracks land
  // with NO program at all, the player resolves program 0, and the NES bank's slot 0 is Pulse12 —
  // which is exactly the user's two reports: the kick came out as "a tone that sounds like a pulse"
  // instead of the synthesized drum (the round-25 one-shot `spuLoop` fix was necessary but could not
  // be heard, because the kick's articulation was never selected), and the noise channel played the
  // pulse too instead of its generator. A real `$F5-$F7` later in the stream still overrides this.
  if (noiseChannel || kickChannel) {
    const NesVoiceIndex channelVoice = kickChannel ? NesVoiceIndex::Kick : NesVoiceIndex::Noise;
    Event seed = landedEvent(Category::Control, "Instrument", 0,
                             static_cast<std::uint8_t>(nesProgramNumber(channelVoice, 0)), 0, 0);
    seed.operand = nesProgramNumber(channelVoice, 0);
    track.events.push_back(seed);
    ++tally.instrumentChanges;
  }

  for (const Ff3Event& entry : source.events) {
    // The song's outer cycle starts here: the model's `LoopStart` must precede the body, and the cycle's
    // destination is an ordinary music byte, so it is found by offset (exactly as in the FF2 landing).
    if (hasCycle && !loopBodyPlaced && entry.offset == cycleBodyOffset) {
      Event start = landedEvent(Category::Loop, "LoopStart", 0, 0, tick, 0);
      start.operandBytes = 0;
      track.events.push_back(start);
      loopBodyIndex = static_cast<std::uint32_t>(track.events.size() - 1);
      loopBodyPlaced = true;
      track.loops = true;
    }
    const std::uint8_t opcode = entry.opcode;
    const std::uint32_t landedIndex = static_cast<std::uint32_t>(track.events.size());

    if (opcode < 0xC0) {
      const auto found = noteByOffset.find(entry.offset);
      if (found == noteByOffset.end()) {
        tally.losses.push_back("an FF3 note event had no note record");
        continue;
      }
      const Ff3Note& note = *found->second;
      const std::int32_t span = masterTick(note.lengthTicks);  // ties are already inside it

      if (noiseChannel && note.key != lastNoiseKey) {
        // The flag the whole noise design hangs on: raised (or re-armed with a new period code)
        // before the note it applies to, so a target switches its generator rather than playing the
        // placeholder sample.
        Event flag = landedEvent(Category::Control, "NoiseOn", opcode,
                                 static_cast<std::uint8_t>(note.key & 0xFF), tick, 0);
        flag.operandBytes = 0;  // the source's own byte for this fact is the note that follows
        track.events.push_back(flag);
        noiseOn = true;
        lastNoiseKey = note.key;
        ++tally.noiseFlags;
      }

      Event event = landedEvent(Category::Note, kickChannel ? "Kick" : "Note", opcode,
                                note.lengthCode, tick, span);
      event.duration = span;
      // Channel 3 (the triangle) is an octave below the squares for the same written octave; the kick
      // has no pitch of its own.
      //
      // THE KICK'S KEY IS THE ONE THE DRIVER PLAYS AT THE DRUM'S OWN RATE (nes_bank.h's
      // `kNesDrumPlayKey`), not -1. `-1` meant "no pitch" and the APP's player honours that for a
      // Percussion track, but the exported sequence goes to the FF7 driver, which transposes by its own
      // table: key 24 gives 0x0800 (one octave low, a 56 ms thump) and key 36 gives 0x1000, unity - the
      // 28 ms recording at its own rate, which is what the app plays.
      event.key = kickChannel ? kNesDrumPlayKey
                              : (source.channel == Ff3Channel::Triangle ? note.key - 12 : note.key);
      // THE ENVELOPE, EXPANDED INTO VOLUME EVENTS. volume = channelVolume * (envelopeValue + modification);
      // the modification is not modelled, so the level alone is scaled by the channel volume, and the model's
      // operand is 0..127 against the driver's 0..15.
      //
      // THE NOISE CHANNEL IS INCLUDED, ON THE USER'S INSTRUCTION: "Fanfare definitely has an issue with the
      // noise envelope, if you can't do it via ADSR then do it via the expression settings and expression
      // fades. When it can be done via ADSR we should be though." A single articulation's ADSR cannot do
      // what this channel needs - the driver's envelope has a PER-NOTE release at 3/4 of each note - and the
      // fitted approximation was measured missing by tens of milliseconds (docs/67 §12.4 #4: still at
      // 0.11/0.37/0.70 of full scale where the hardware is silent, tails 70-150 ms long). So the noise
      // envelope now travels as expression like the squares' does, and `nes_rom.cpp` leaves the noise
      // articulation neutral rather than fitting an ADSR that would multiply on top of it.
      if (envelopes != nullptr && volumeEnvelope >= 0 &&
          static_cast<std::size_t>(volumeEnvelope) < envelopes->size() && !kickChannel &&
          source.channel != Ff3Channel::Triangle) {   // CHANNEL 3 IS A GATED CHANNEL (the user: "it is
                                                       // either on or off, so the volume effects playing on
                                                       // channel 3 are incorrect"): the 2A03 triangle has no
                                                       // volume register at all, and the driver gives it the
                                                       // PITCH envelope only. Scaling its volume invents an
                                                       // effect the hardware cannot play.
        const Ff3AsrEnvelope& curve = (*envelopes)[static_cast<std::size_t>(volumeEnvelope)];
        // ONE CALL PER NES FRAME, NOT PER MUSIC TICK. The driver's envelope routine runs every frame
        // (nes_ff3.h's `ff3EnvelopeStepTicks` carries the disassembly), so a step is `2 * bpm / 150`
        // MASTER ticks: 2 at the frame law's reference tempo, 2.2 at Battle 2's 165 BPM.
        //
        // `ff3EnvelopeStepTicks` RETURNS MASTER TICKS ALREADY: multiplying by `kNesTicksToMaster` here as
        // well was a double conversion (4.4 ticks per step, half speed), which is why the ramp never
        // landed inside a note and every operand stayed at full scale.
        const double stepTicks = ff3EnvelopeStepTicks(streamTempo);
        const bool traceEnvelope = akseq::base::debugEnvSet("AKSEQ_NES_ENV_DEBUG");
        int traced = 0;        // ONE WRITE PER MASTER TICK, SAMPLING THE ENVELOPE AT THAT TICK.
        //
        // The driver calls its envelope routine once per VIDEO FRAME (60 Hz) and a master tick is
        // `bpm/150` frames, so the two rates only coincide at 150 BPM. BELOW 75 BPM a tick is SHORTER
        // than a frame and the envelope advances more than one step per tick: the steps land 1 tick
        // apart, sometimes twice on one tick. The AKAO delta stream cannot place a write 1 or 2 ticks
        // after a note's start (a note byte must hold a delta-table entry of at least 3), so the encoder
        // has to move them, and two that land on one tick collapse to the last.
        //
        // Emitting every STEP was therefore asking for a grid the target does not have. What a driver can
        // actually hold is ONE level per tick, so the honest sample is the level at the START of each
        // tick - which is exactly what the FF1 landing now does, for exactly this reason. Measured on
        // FF3 `Lute of Noah` (song 4), the song the user reported: peak level error 93 of 127 on track 2
        // and RMS 6.85 before this change; see tests/nes_volume.cpp.
        // THE FORCED RELEASE, AT 3/4 OF THE NOTE (docs/38 §4.2: "at note start the driver sums the note's
        // length plus ties and sets the sustain time to 3/4 of that total; when it expires the note is
        // forced from sustain to release"). Passing 0 here meant the release phase was never played and the
        // note was simply CUT at its end wherever the sustain had left the level - the user's "missing a
        // crescendo fade ... fade out" on Crystal Cave, and the reason FF3 notes end abruptly when the NSF
        // fades them.
        const std::int32_t releaseTick = tick + (span * 3) / 4;
        const std::vector<Ff3EnvelopeStep> steps =
            ff3EnvelopeSteps(curve, tick, stepTicks, releaseTick);
        std::size_t nextStep = 0;
        int heldLevel = static_cast<int>(steps.empty() ? 0 : (steps.front().level & 0x0F));
        std::int32_t lastTickWritten = -1;
        // THE CURVE IS WRITTEN AS ITS VERTICES, NOT AS EVERY FRAME.
        //
        // The driver steps the level once per frame, but the target's `0xA9 ExpressionFade` is a LINEAR RAMP
        // of any length: a straight run of frames is ONE fade, exactly. Emitting every frame instead asks
        // for a write every 1-2 ticks, and the delta stream cannot place a control 1 or 2 ticks after a
        // note's start - so the layout moves them and the ramp LAGS (measured on FF3 Battle 1 after the
        // release phase made the curves denser: peak level error 10 units at tick 147).
        //
        // A vertex is kept wherever the SLOPE CHANGES: the attack's peak, a tremolo's every turn, a point
        // where the release takes over, and the note's last tick. Between two vertices the codec writes one
        // fade, which the driver plays as the same straight line - so a crescendo or a fade-out becomes
        // exactly what the user asked for ("we should be using the expression fade ins and outs for these")
        // and a tremolo keeps every turn it needs.
        struct Sample {
          std::int32_t tick = 0;
          int level = 0;
        };
        std::vector<Sample> samples;
        samples.reserve(static_cast<std::size_t>(span) + 1);
        for (std::int32_t offset = 0; offset < span; ++offset) {
          const std::int32_t at = tick + offset;
          while (nextStep < steps.size() && steps[nextStep].tick <= at) {
            heldLevel = static_cast<int>(steps[nextStep].level & 0x0F);
            ++nextStep;
          }
          if (at == lastTickWritten) continue;  // the loop can only produce one sample per tick
          lastTickWritten = at;
          samples.push_back(Sample{at, heldLevel});
        }
        for (std::size_t i = 0; i < samples.size(); ++i) {
          const bool firstSample = i == 0;
          const bool lastSample = i + 1 == samples.size();
          int slopeIn = 0;
          int slopeOut = 0;
          if (i > 0) slopeIn = samples[i].level - samples[i - 1].level;
          if (i + 1 < samples.size()) slopeOut = samples[i + 1].level - samples[i].level;
          // A vertex at a slope change; the endpoints always count. A run of EQUAL levels is a hold, and its
          // two ends are all it needs - which is why a long sustained note costs no writes at all.
          const bool vertex = firstSample || lastSample || slopeIn != slopeOut;
          if (!vertex) continue;
          // NOTHING IN THE NOTE'S OWN FIRST TWO TICKS. AKAO's note byte must hold a delta-table entry and the
          // smallest is 3, so a control 1 or 2 ticks after a note's start cannot be written in place: the
          // re-grid pushes it to +3 and the level then holds for an extra tick (measured on FF3 song 4 track
          // 2: peak 4 units at tick 123, and 10 on Battle 1 before the release phase widened the curves).
          // Skipping them here is the same approximation at the MODEL level, where the export can reproduce
          // it exactly: the attack stays on the note's tick and the next write is a fade long enough to
          // reach the level that belongs further in.
          if (!firstSample && samples[i].tick - tick < 3 && samples[i].tick > tick) continue;
          // THE LEVEL HAS TO REACH 127 AT FULL SCALE: `level/channelVolume` are both 0..15, and the old
          // `(level * channelVolume * 8) / 15` topped out at `channelVolume * 8` = 120 of 127 even at
          // volume 15 - a permanent 0.5 dB shortfall on every FF3 note, which is part of the user's
          // "the volumes still aren't 100%". `127 / (15 * 15)` keeps the same ratio and lands on 127.
          // The channel volume is the one IN FORCE at this note (`channelVolumeNow`), not the value the
          // track ends with.
          const int scaled = (samples[i].level * channelVolumeNow * 127) / (15 * 15);
          if (traceEnvelope && traced < 12) {
            std::printf("env-trace ch=%d env=%d note tick=%d span=%d chanVol=%d at=%d level=%d scaled=%d\n",
                        static_cast<int>(source.channel), volumeEnvelope, tick, span,
                        channelVolumeNow, static_cast<int>(samples[i].tick), samples[i].level, scaled);
            ++traced;
          }
          Event volume = landedEvent(Category::Control, "Volume", 0,
                                     static_cast<std::uint8_t>(std::clamp(scaled, 0, 127)),
                                     samples[i].tick, 0);
          volume.operand = std::clamp(scaled, 0, 127);
          track.events.push_back(volume);
        }
        ++tally.volumeChanges;
      }
      event.signedOperand = static_cast<std::int32_t>(opcode >> 4);
      // THE SLIDE THIS NOTE OWES, from the pitch envelope it selected and/or the sweep in force. Pushed
      // BEFORE the note bytes, so the codec's cursor is on the note's own tick and the piano roll bends
      // this note rather than the one before it (whose span ends exactly here). The kick has no pitch and
      // the noise channel's key is a period code, so neither takes one.
      if (!kickChannel && !noiseChannel) {
        landPitchSlides(pitchEnvelopeNow, event.key, span, streamTempo, tick, track.events, tally);
        landSweepSlide(sweepByteNow, event.key, span, streamTempo, tick, track.events, tally);
      } else if (!kickChannel && source.channel != Ff3Channel::Triangle) {
        // NO VOLUME ENVELOPE: THE DRIVER'S DEFAULT DECAY (docs/38 §4.2).
        //
        // "For notes with no volume envelope, the driver applies a default decay from the table at
        // `36:8815` = 48 36 24 1B 18 12 0D 0C 09 07 06 04 03 02 01 00 - exactly 3/4 of each length code's
        // ticks (96->72, 48->36, 24->18, ...), so the default decay reproduces the auto-release ratio."
        // So such a note starts at the channel's level and fades to SILENCE over 3/4 of its own length - a
        // fade-out the export was not playing at all: FF3 song 7's (Fanfare) noise channel and its six
        // percussion hits wrote no expression, so they simply stopped.
        //
        // Two writes are all the format needs: the level on the note's tick and 0 at the 3/4 point, which
        // the codec turns into ONE `0xA9 ExpressionFade` - the user's own prescription ("do it via the
        // expression settings and expression fades").
        const int fullLevel = std::clamp((channelVolumeNow * 127) / 15, 0, 127);
        track.events.push_back(landedEvent(Category::Control, "Volume", 0,
                                           static_cast<std::uint8_t>(fullLevel), tick, 0));
        const std::int32_t decayEnd = tick + (span * 3) / 4;
        if (decayEnd > tick) {
          track.events.push_back(landedEvent(Category::Control, "Volume", 0, 0, decayEnd, 0));
        }
        ++tally.defaultDecays;
      }
      track.events.push_back(event);
      landedIndexByOffset[entry.offset] = static_cast<std::uint32_t>(track.events.size() - 1);
      if (kickChannel) ++tally.percussionEvents;
      if (noiseChannel && volumeEnvelope >= 0) {
        // The noise channel's own note time per envelope, so the fitted ADSR is the shape the channel
        // actually spends the song in.
        envelopeSpanTicks[volumeEnvelope] += span;
      }
      ++tally.notes;
      tick += span;
      continue;
    }

    if (opcode < 0xD0) {
      const std::int32_t span = masterTick(ff3DurationOf(opcode & 0x0F));
      Event event = landedEvent(Category::Rest, "Rest", opcode, opcode & 0x0F, tick, span);
      event.duration = span;
      track.events.push_back(event);
      landedIndexByOffset[entry.offset] = landedIndex;
      ++tally.rests;
      tick += span;
      continue;
    }

    if (opcode < 0xE0) {
      // TIE: already folded into its note's span by the decoder (and FF3 requires it to follow the
      // note, docs/38 §2.2), so only the count moves here.
      ++tally.tiesFolded;
      continue;
    }

    if (opcode == 0xE0) {
      Event event = landedEvent(Category::Tempo, "TempoBpm", opcode, entry.operands[0], tick, 0);
      event.operand = static_cast<std::int32_t>(entry.operands[0]);  // FF3's tempo IS the BPM
      event.raw[1] = entry.operands[0];
      event.operandBytes = entry.operandBytes;
      track.events.push_back(event);
      landedIndexByOffset[entry.offset] = landedIndex;
      if (entry.operands[0] > 0) streamTempo = static_cast<double>(entry.operands[0]);
      ++tally.tempoChanges;
      continue;
    }

    if (opcode < 0xEF) {
      // CHANNEL 3 IS GATED, as in FF2: consume the volume opcode and emit nothing for the triangle.
      if (source.channel == Ff3Channel::Triangle) continue;
      // `$E1-$EE`: channel volume 2..15 (there is no "1", docs/38 §2.3). See `channelVolumeNow` above:
      // this is the ENVELOPE's multiplier, so it emits a level of its own only when no envelope is
      // selected - otherwise it would fight every envelope write with an absolute value.
      channelVolumeNow = static_cast<int>(opcode) - 0xE0 + 1;
      if (volumeEnvelope < 0) {
        Event event = landedEvent(Category::Control, "Volume", opcode,
                                  static_cast<std::uint8_t>(channelVolumeNow), tick, 0);
        track.events.push_back(event);
        landedIndexByOffset[entry.offset] = landedIndex;
        ++tally.volumeChanges;
      } else {
        landedIndexByOffset[entry.offset] = landedIndex;
        ++tally.channelVolumeFoldings;
      }
      continue;
    }

    if (opcode < 0xF5) {
      Event event = landedEvent(Category::Control, "Octave", opcode,
                                static_cast<std::uint8_t>(opcode - 0xEF), tick, 0);
      track.events.push_back(event);
      landedIndexByOffset[entry.offset] = landedIndex;
      ++tally.octaveChanges;
      continue;
    }

    if (opcode < 0xF8) {
      // TIMBRE `$F5-$F7 vv pp`: duty + volume-envelope INDEX + pitch-envelope INDEX. Three source
      // bytes, which is exactly the model's `raw`; the two indices also get the model's own fields,
      // and the OPERAND is the program number the opcode's own duty selects (nes_bank.h's contract).
      const NesVoiceIndex voice =
          source.channel == Ff3Channel::Triangle
              ? NesVoiceIndex::Triangle
              : (source.channel == Ff3Channel::Noise
                     ? NesVoiceIndex::Noise
                     : (source.channel == Ff3Channel::Kick
                            ? NesVoiceIndex::Kick
                            : (opcode == 0xF5   ? NesVoiceIndex::Pulse12
                               : opcode == 0xF6 ? NesVoiceIndex::Pulse25
                                                : NesVoiceIndex::Pulse50)));
      const int instrumentIndex = static_cast<int>(entry.operands[0]) & 0x0F;
      (void)instrumentIndex;  // the envelope INDEX travels in signedOperand/raw, not in the program
      // THE PROGRAM IS THE VOICE, ALWAYS SLOT 0. This used to be
      // `nesProgramNumber(voice, operands[0] & 0x0F)` - the volume-envelope index OR'd into the
      // instrument slot - which resolves correctly in REPLACE mode (the bank maps all sixteen slots of
      // a voice onto that voice's one articulation) but is off the key everything else uses:
      // `buildNesBankForImport`'s program map aside, the MAPPER (`ui/shell.cpp`, keys from
      // `nesProgramNumber(rows[i]->voice, 0)`) and the FF123 default TRANSPOSE table (`nesImportDefaultsFor`)
      // are addressed by `voice*16`. Measured across the corpus by `tests/nes_notes.cpp`: every FF3 song
      // emitted programs like 36 (Pulse50*16 + 4), 34 and 19 - not one of them a voice's own number,
      // so a MAPPED FF3 import selected the wrong FF7 instrument on every track and got no octave
      // correction. The envelope indices already have their own homes (`signedOperand`, `raw[1]`).
      Event event = landedEvent(Category::Control, "Instrument", opcode,
                                static_cast<std::uint8_t>(nesProgramNumber(voice, 0)), tick, 0);
      event.operand = nesProgramNumber(voice, 0);
      event.target = entry.operands[1];
      // As in FF2's `$F6`: the volume envelope's index needs a home that the program number no
      // longer provides, and `signedOperand` is the model's spare int32.
      event.signedOperand = static_cast<std::int32_t>(entry.operands[0]);
      volumeEnvelope = static_cast<int>(entry.operands[0]) & 0x0F;
      event.raw[1] = entry.operands[0];
      event.raw[2] = entry.operands[1];
      event.operandBytes = entry.operandBytes;
      // FF3'S PITCH ENVELOPE IS THE THIRD OPERAND: `$F5-$F7 vv pp` selects index `pp` (see nes_ff3.h's
      // `decodeFf3PitchEnvelopes` for the 36:9EAB table and its two-byte entries). The selection is the
      // arm event, so the decoded shape rides here — and it is THE hardware vibrato the trace shows on
      // song 42's first square: index 7 is `18 00 06 FF 06 01 FC`, a 24-frame delay then a 6/6 square,
      // 5.01 Hz at +/-1 period unit.
      //
      // THE SAME TABLE IS FF3'S SLIDE TABLE, and the two are told apart by the SHAPE rather than by the
      // index: an envelope whose offsets average out over its cycle is the LFO armed here (env 7, the
      // one the hardware trace verifies), and one whose pitch ENDS somewhere else is a `0xA4` glide
      // landed per note by `landPitchSlides` — env 4's one-frame blip, env 8's one-way fall, the 50/24-
      // frame lead-in of env 2 and env 9, env 12's stepping figure. Arming those as `0xB4` is what made
      // a one-way movement wobble where the hardware moved once.
      const int pitchIndex = entry.operands[1];
      pitchEnvelopeNow = PitchEnvelopeSteps{};
      if (pitchEnvelopes != nullptr && pitchIndex >= 0 &&
          pitchIndex < static_cast<int>(pitchEnvelopes->size())) {
        const Ff3PitchEnvelope& pitch = (*pitchEnvelopes)[static_cast<std::size_t>(pitchIndex)];
        if (pitch.present && !pitch.steps.empty()) {
          pitchEnvelopeNow = pitchStepsFromFf3(pitch);
          event.vibrato = vibratoFromPitchSteps(pitchEnvelopeNow, streamTempo);
          event.hasVibrato = pitchEnvelopeIsVibrato(pitchEnvelopeNow);
        }
      }
      track.events.push_back(event);
      // THE INDEXED VOLUME ENVELOPE IS SOUNDED NOW (this note used to say it was not, and pushed a loss
      // entry saying so even after the note branch above began expanding the curve into Volume events -
      // a stale claim in a report is worse than no claim). The index survives in `signedOperand`/`target`,
      // the tables at 36:9A7C are decoded by `decodeFf3VolumeEnvelopes`, and every note expands them into
      // expression writes with the forced release (docs/38 §4.2); the tally's `volumeChanges` is the count.
      ++tally.instrumentChanges;
      continue;
    }

    if (opcode == 0xF8) {
      // HARDWARE SWEEP (`$F8 eppp nsss`, docs/38 §2.5): the raw `$4001` byte, landed as the source fact
      // it is, and kept as the CHANNEL STATE that decides whether the notes after it glide. FF1 and FF2
      // never reach the sweep unit for music (see `landSweepSlide`), so this is FF3's alone.
      Event event = landedEvent(Category::Control, "Sweep", opcode, entry.operands[0], tick, 0);
      event.raw[1] = entry.operands[0];
      event.operandBytes = entry.operandBytes;
      sweepByteNow = entry.operands[0];
      track.events.push_back(event);
      landedIndexByOffset[entry.offset] = landedIndex;
      ++tally.sweptNotes;
      continue;
    }

    if (opcode == 0xF9 || opcode == 0xFA) {
      // The noise presets set octave, volume AND envelope (docs/38 §2.3), so the model records the
      // command as a control change rather than three separately inferred ones.
      Event event = landedEvent(Category::Control,
                                opcode == 0xF9 ? "HiHatPreset" : "SnarePreset", opcode, 0, tick, 0);
      event.operandBytes = 0;
      volumeEnvelope = opcode == 0xF9 ? 0 : 1;
      channelVolumeNow = opcode == 0xF9 ? 8 : 15;
      track.events.push_back(event);
      landedIndexByOffset[entry.offset] = landedIndex;
      continue;
    }

    if (opcode == 0xFB) {
      // COUNTED LOOP BEGIN, ALREADY UNROLLED by the walk: emitting a `LoopStart` here would ask AKAO to
      // repeat a body that is already present. Only the tally records the source's counter.
      ++tally.countableLoops;
      tally.loopPlays += static_cast<int>(entry.operands[0]);
      landedIndexByOffset[entry.offset] = landedIndex;
      continue;
    }

    if (opcode == 0xFC || opcode == 0xFD) {
      // LOOP END / VOLTA: the walk already took the branch (and on a volta pass it left the phrase
      // early), so this is a source fact with nothing left to schedule.
      continue;
    }

    if (opcode == 0xFE) {
      // GOTO. Every intermediate goto is already reflected in the walk order, so it emits nothing —
      // EXCEPT the one that closed the song's cycle, which becomes the model's unbounded loop.
      //
      // AND "THE ONE THAT CLOSED THE CYCLE" IS A TEST, NOT `loopsForever`. Every `$FE` in a looping
      // channel used to emit a `LoopForever` - an inner repeat's goto as well as the closing one - and the
      // codec writes each of those as a `0xC9` (the endless-loop placeholder, operand 1). MEASURED on FF3
      // song 3 (Elia), the user's "there's also a repeat sequence that was ignored": track 2 carried
      // `LoopUntil@8` with NO `LoopStart` before it, in front of the real `LoopStart@8` - so the player
      // paired the dangling end with the outer start, closed an EMPTY loop body, and the phrase repeat the
      // walk had already unrolled was gone as well. The test is the destination: only a goto whose target
      // is the channel's own cycle start closes the song.
      if (!source.loopsForever) continue;
      const auto gotoEdge = edgeByCommand.find(entry.offset);
      if (gotoEdge == edgeByCommand.end() || gotoEdge->second->destOffset != source.loopDest) continue;
      Event event = landedEvent(Category::Jump, "LoopForever", opcode, 0, tick, 0);
      event.target = loopBodyIndex;
      track.events.push_back(event);
      ++tally.infiniteLoops;
      track.loops = true;
      track.loopPoint = loopBodyIndex;
      track.loopEnd = static_cast<std::uint32_t>(track.events.size() - 1);
      landedIndexByOffset[entry.offset] = landedIndex;
      continue;
    }

    if (noiseChannel && noiseOn) {
      // The flag has to be turned off before the channel ends, or a target would keep generating
      // noise after the channel stopped asking for it.
      Event off = landedEvent(Category::Control, "NoiseOff", 0, 0, tick, 0);
      off.operandBytes = 0;
      track.events.push_back(off);
      ++tally.noiseFlags;
    }
    Event event = landedEvent(Category::End, "End", opcode, 0, tick, 0);
    event.operandBytes = 0;
    track.events.push_back(event);
    landedIndexByOffset[entry.offset] = landedIndex;
    track.reachedEnd = true;
    break;
  }

  track.endTick = tick;
  // ONLY THE LAST GOTO IS THE SONG'S CYCLE; EVERY EARLIER ONE IS AN INNER REPEAT THE WALK ALREADY
  // UNROLLED.
  //
  // The `$FE` branch above tests the goto's DESTINATION against the channel's cycle start, which is not
  // enough when an inner repeat jumps back to the same place (FF3 song 3's second square does: its
  // `LoopUntil@8` sits in front of the real `LoopStart@8`). A dangling loop end in front of a loop start
  // is worse than no loop at all: the PLAYER pairs a `0xC9` with the NEXT `0xC8`, so it closed an EMPTY
  // body and both the inner phrase's repeats and the song's own cycle were lost - the user's "there's also
  // a repeat sequence that was ignored" on Elia. Whatever the goto graph looks like, exactly one event can
  // close a track's cycle, and it is the one the walk hit LAST.
  {
    int lastForever = -1;
    int foreverCount = 0;
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const Event& event = track.events[i];
      if (event.mnemonic == nullptr || std::string_view(event.mnemonic) != "LoopForever") continue;
      ++foreverCount;
      lastForever = static_cast<int>(i);
    }
    if (foreverCount > 1) {
      std::vector<Event> kept;
      kept.reserve(track.events.size() - static_cast<std::size_t>(foreverCount - 1));
      for (std::size_t i = 0; i < track.events.size(); ++i) {
        const Event& event = track.events[i];
        const bool isForever =
            event.mnemonic != nullptr && std::string_view(event.mnemonic) == "LoopForever";
        if (isForever && static_cast<int>(i) != lastForever) continue;
        kept.push_back(event);
      }
      track.events = std::move(kept);
      // The loop's target and the track's own indices are EVENT INDICES, so they are re-found by name
      // after the removal rather than left pointing at whatever now sits at the old numbers.
      std::uint32_t bodyIndex = 0;
      for (std::size_t i = 0; i < track.events.size(); ++i) {
        const Event& event = track.events[i];
        if (event.mnemonic == nullptr) continue;
        const std::string_view name(event.mnemonic);
        if (name == "LoopStart") bodyIndex = static_cast<std::uint32_t>(i + 1);
        if (name == "LoopForever") {
          track.events[i].target = bodyIndex;
          track.loopEnd = static_cast<std::uint32_t>(i);
        }
      }
      tally.innerGotosFolded += foreverCount - 1;
    }
  }
  // A melodic FF3 channel that sends no `$F5-$F7` still has a channel identity; the third melodic
  // channel is the triangle. (Noise and kick already carry the unconditional seed above, and this
  // call is a no-op for them.)
  seedChannelVoiceIfUnnamed(track,
                            source.channel == Ff3Channel::Triangle ? NesVoiceIndex::Triangle
                                                                   : NesVoiceIndex::Pulse12,
                            tally);
  if (!source.reachedEnd && !source.loopsForever) {
    tally.losses.push_back("a track neither ended nor looped");
  }
  // THE ENVELOPE THE CHANNEL SPENDS THE SONG IN, reported for the noise channel: whichever of its
  // `$F5-$F7` selections owns the most note time. This is what the ADSR fit is made against, because a
  // single articulation can only carry one envelope.
  if (noiseChannel && !envelopeSpanTicks.empty()) {
    std::int32_t most = -1;
    int winner = -1;
    for (const auto& [index, span] : envelopeSpanTicks) {
      if (span > most) {
        most = span;
        winner = index;
      }
    }
    out.noiseEnvelope = winner;
    out.noiseSpanTicks = most;
    // THE MID-SONG ADSR LOSS, MEASURED. A single articulation carries one envelope, so the ones this
    // channel switched to and away from mid-song are dropped - the winner's shape is applied to the whole
    // track. That is the "mid-song ADSR" item on the standing list, and this reports how much of the
    // song is affected (the note time NOT spent in the winning envelope) so the size is known before a
    // per-envelope articulation scheme is built.
    if (envelopeSpanTicks.size() > 1) {
      std::int32_t total = 0;
      for (const auto& [index, span] : envelopeSpanTicks) {
        (void)index;
        total += span;
      }
      out.envelopesSeen = static_cast<int>(envelopeSpanTicks.size());
      out.envelopeLossTicks = total - most;
    }
  }
}

}  // namespace

NesHubSong ff1ToHub(const Ff1Song& song) {
  NesHubSong out;
  akseq::codec::akao::Sequence& sequence = out.sequence;
  NesImportTally& tally = out.tally;

  sequence.driver = SourceDriver::Nes;
  sequence.ppqn = kPpqn;
  sequence.id = song.trackNumber;
  sequence.diagnostics.push_back(
      "imported from Final Fantasy (NES): one NES tick = 2 master ticks (docs/39 1)");
  for (const std::string& line : song.diagnostics) sequence.diagnostics.push_back(line);

  for (const Ff1Track& source : song.tracks) {
    Track track;
    track.offset = static_cast<std::uint32_t>(sequence.tracks.size());
    landTrack(source, track, out);
    sequence.noteCount += static_cast<std::size_t>(std::count_if(
        track.events.begin(), track.events.end(),
        [](const Event& event) { return event.category == Category::Note; }));
    ++tally.tracks;
    sequence.tracks.push_back(std::move(track));
  }

  if (tally.perTrackTempos > 1) {
    // Not a loss in the model (per-track is richer than every target), but the number a target's
    // conversion owes: AKAO's tempo is global.
    tally.losses.push_back(
        "FF1's tempo is per channel and " + std::to_string(tally.perTrackTempos) +
        " tracks carry their own; a target with one global tempo must tally the narrowing");
  }
  return out;
}

NesHubSong ff2ToHub(const Ff2Song& song) {
  NesHubSong out;
  akseq::codec::akao::Sequence& sequence = out.sequence;
  NesImportTally& tally = out.tally;

  sequence.driver = SourceDriver::Nes;
  sequence.ppqn = kPpqn;
  sequence.id = song.trackNumber;
  sequence.diagnostics.push_back(
      "imported from Final Fantasy II (NES): one NES tick = 2 master ticks (docs/39 1)");
  for (const std::string& line : song.diagnostics) sequence.diagnostics.push_back(line);

  for (const Ff2Track& source : song.tracks) {
    Track track;
    track.offset = static_cast<std::uint32_t>(sequence.tracks.size());
    if (!source.present) {
      // An absent channel keeps its track, so the NES channel -> master track map stays 1:1 and a
      // consumer can rely on track N being channel N.
      ++tally.absentChannels;
      sequence.diagnostics.push_back("an absent FF2 channel landed as an empty track");
    } else {
      landFf2Track(source, track, out);
    }
    sequence.noteCount += static_cast<std::size_t>(std::count_if(
        track.events.begin(), track.events.end(),
        [](const Event& event) { return event.category == Category::Note; }));
    ++tally.tracks;
    sequence.tracks.push_back(std::move(track));
  }

  // THE CROSS-TRACK STOP/RESUME, MEASURED (docs/37 1, 2.3): a `$FF` in FF2 does not merely end the channel
  // that carries it - the FIRST channel to reach one stops the WHOLE song and resumes the previously
  // playing channel. This import models `$FF` per track (each track ends where its own stream ended), so
  // the two readings agree ONLY when every track reaches its `$FF` at the same tick, which is what a
  // well-formed song does. When they disagree, the difference IS how much the import overruns the
  // hardware, and this reports it rather than leaving it to be discovered by ear.
  {
    std::int32_t earliest = -1;
    std::int32_t latest = 0;
    bool allReachedEnd = true;
    for (const Ff2Track& source : song.tracks) {
      if (!source.present) continue;
      if (!source.reachedEnd) {
        allReachedEnd = false;
        continue;
      }
      if (earliest < 0 || source.endTick < earliest) earliest = source.endTick;
      if (source.endTick > latest) latest = source.endTick;
    }
    if (earliest >= 0 && latest > earliest) {
      sequence.diagnostics.push_back(
          "FF2 cross-track stop/resume: the channels reach `$FF` at different ticks (" +
          std::to_string(earliest) + " to " + std::to_string(latest) + ", a spread of " +
          std::to_string(latest - earliest) +
          ") - the hardware stops the whole song at the FIRST one and resumes the previously playing "
          "channel, which this import does not model, so these tracks play past that point");
      tally.crossTrackStopSpreadTicks = latest - earliest;
    }
    if (!allReachedEnd) {
      sequence.diagnostics.push_back(
          "FF2 cross-track stop/resume: at least one channel never reaches `$FF` on the walked pass, so "
          "the song's stop/resume structure is a cycle rather than a linear end");
    }
  }
  return out;
}

NesHubSong ff3ToHub(const Ff3Song& song, const std::vector<Ff3AsrEnvelope>* envelopes,
                    const std::vector<Ff3PitchEnvelope>* pitchEnvelopes) {
  NesHubSong out;
  akseq::codec::akao::Sequence& sequence = out.sequence;
  NesImportTally& tally = out.tally;

  sequence.driver = SourceDriver::Nes;
  sequence.ppqn = kPpqn;
  sequence.id = song.trackNumber;
  sequence.diagnostics.push_back(
      "imported from Final Fantasy III (NES): one NES tick = 2 master ticks (docs/39 1)");
  sequence.diagnostics.push_back(
      "the noise channel is a flag on a placeholder program (docs/39 3.3); the kick is a "
      "percussion voice whose sample the bank builder synthesizes (docs/39 5)");
  for (const std::string& line : song.diagnostics) sequence.diagnostics.push_back(line);

  for (const Ff3Track& source : song.tracks) {
    Track track;
    track.offset = static_cast<std::uint32_t>(sequence.tracks.size());
    if (!source.present) {
      ++tally.absentChannels;
      sequence.diagnostics.push_back("an absent FF3 channel landed as an empty track");
    } else {
      landFf3Track(source, track, out, envelopes, pitchEnvelopes);
    }
    sequence.noteCount += static_cast<std::size_t>(std::count_if(
        track.events.begin(), track.events.end(),
        [](const Event& event) { return event.category == Category::Note; }));
    ++tally.tracks;
    sequence.tracks.push_back(std::move(track));
  }
  return out;
}

}  // namespace akseq::codec::nes
