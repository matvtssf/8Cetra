// Akao Sequencer — MIDI MODULATION DETECTION for the import (docs/153 §153.3/§153.4).
//
// WHY THIS IS SHARED, NOT COPIED. The analysis pass reports what the file's modulation looks like and the
// converter decides how to map it. If those two walked the CC 1 stream with different rules, the report the
// user approved and the events written could disagree — exactly the class of defect this project keeps
// finding. So both call this module.
//
// WHAT "VIBRATO" MEANS HERE. A MIDI file cannot say "vibrato delay". It says: a CC 1 stream that is zero
// for a while, then rises (the user's "music turns on the vibrato later"), or rises/falls continuously, or
// oscillates. The detector turns those shapes into the facts a target operand needs:
//   * delay — the median ticks from a note-on to the first meaningful (>=4) CC 1 value, when that onset is
//     consistently later than the note (the user's "set the delay to 0 or detect it" choice);
//   * constant — modulation already in force before the first note (delay 0);
//   * depth — the stream's excursion in cents, scaled through the file's RPN 5 modulation depth range;
//   * rate — only from an actual oscillation (>= 4 direction reversals); CC 1 as pure depth automation
//     carries no rate, and a fabricated rate would be a guess.
// Ticks are the model's 48-PPQN ticks; `ticksToSeconds` comes from the file's tempo map so a rate can be
// reported in Hz.

#ifndef AKSEQ_MIDI_MIDI_MODULATION_H
#define AKSEQ_MIDI_MIDI_MODULATION_H

#include <cstdint>
#include <vector>

namespace akseq::midi {

struct MidiCcPoint {
  std::int32_t tick = 0;
  int value = 0;
};

struct MidiNoteSpan {
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
};

struct MidiVibratoDetection {
  bool detected = false;
  // Modulation is already non-zero before the first note sounds: the driver would start its LFO at the
  // note start (delay 0), and the controller becomes the depth.
  bool constant = false;
  // Median ticks from each note-on to the first meaningful CC 1 value, when that is later than the note.
  int delayTicks = 0;
  int delaySpread = 0;     // max-min of the collected offsets; small means the file is consistent
  int onsetSamples = 0;
  // Oscillation only: >= 4 reversals of at least 8 CC steps.
  double rateHz = 0.0;
  // Peak-to-peak pitch excursion in cents, the target depth law's input.
  double depthCents = 0.0;
  int eventCount = 0;
  int rampCount = 0;  // monotone CC 1 runs (>=3 events, <=48-tick gaps): depth automation
};

// `ticksToSeconds` converts the model tick span to seconds for the rate estimate; pass the average from
// the file's tempo map (0 falls back to 120 BPM at 48 PPQN inside the function).
[[nodiscard]] MidiVibratoDetection detectMidiVibrato(const std::vector<MidiCcPoint>& cc1,
                                                    const std::vector<MidiNoteSpan>& spans,
                                                    double ticksToSeconds,
                                                    double modulationDepthCents);

}  // namespace akseq::midi

#endif  // AKSEQ_MIDI_MIDI_MODULATION_H
