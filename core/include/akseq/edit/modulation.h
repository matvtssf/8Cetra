// Akao Sequencer — where a track's modulation is on, in one place.
//
// The track list needs to show where a vibrato or tremolo was turned on and where it was turned off,
// and clicking one should open a picture of the shape with its settings. Both need the same thing: the
// SPANS of modulation per track, with the settings that were in force, derived from the event stream in
// one place rather than by each caller walking the events itself.
//
// This is deliberately outside the player. The player applies modulation to voices as it renders; this
// answers "where is it, and what was it" for the UI and for tests, and it can be checked without
// rendering a sample.
//
// THE STATE IS STICKY, which is the whole reason this is not a simple scan for opcodes. A 0xB4 sets the
// delay, rate and SHAPE, a 0xB5 sets the DEPTH, and a 0xB6 turns it off - and the settings persist
// across notes until changed, exactly as the FF4/5/6 driver does. So a 0xB5 that arrives after a 0xB4
// does not start a new span; it changes the depth of the one already open, which is why the spans carry
// the settings as of their START and a listener who wants the latest value reads the events.

#ifndef AKSEQ_EDIT_MODULATION_H
#define AKSEQ_EDIT_MODULATION_H

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"

namespace akseq::edit {

struct ModulationSpan {
  std::uint8_t track = 0;
  bool isTremolo = false;         // false is vibrato
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;       // where it was switched off, or the track's last tick if still on
  bool stillOn = false;           // nothing turned it off before the track ended
  int delay = 0;                  // 0xB4/0xB8 operand 1, in ticks
  int rate = 0;                   // operand 2
  int shape = 6;                  // operand 3, an index into the driver's LFO tables
  int depth = 0;                  // from 0xB5/0xB9; bit 7 selects the range, low bits scale it
};

// The spans over the whole sequence, in tick order then track order.
//
// A span opens at the 0xB4/0xB8 that switches the effect on and closes at the matching 0xB6/0xBA. A
// second 0xB4 while one is already open does NOT close the first: the driver just updates the settings,
// so the span continues and its recorded settings stay those at its start.
[[nodiscard]] inline std::vector<ModulationSpan> modulationSpans(const codec::akao::Sequence& seq) {
  struct State {
    bool on = false;
    bool isTremolo = false;
    std::int32_t startTick = 0;
    int delay = 0;
    int rate = 0;
    int shape = 6;
    int depth = 0;
  };

  std::vector<ModulationSpan> spans;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    State state;
    std::int32_t lastTick = 0;
    for (const auto& e : seq.tracks[t].events) {
      lastTick = std::max(lastTick, e.tick);
      const bool isVibratoOp = e.opcode == 0xB4 || e.opcode == 0xB5 || e.opcode == 0xB6;
      const bool isTremoloOp = e.opcode == 0xB8 || e.opcode == 0xB9 || e.opcode == 0xBA;
      if (!isVibratoOp && !isTremoloOp) continue;

      const bool tremolo = isTremoloOp;
      const bool turningOff = e.opcode == 0xB6 || e.opcode == 0xBA;
      if (turningOff) {
        // Only the matching kind turns a span off, so a 0xB6 does not close a tremolo.
        if (state.on && state.isTremolo == tremolo) {
          spans.push_back(ModulationSpan{static_cast<std::uint8_t>(t), state.isTremolo,
                                         state.startTick, e.tick, false, state.delay, state.rate,
                                         state.shape, state.depth});
          state.on = false;
        }
        continue;
      }

      const bool isOn = e.opcode == 0xB4 || e.opcode == 0xB8;
      if (isOn) {
        // A different kind switching on closes whatever was running, because a track's vibrato and
        // tremolo are separate states but a span cannot straddle the change without lying about which
        // one it is.
        if (state.on && state.isTremolo != tremolo) {
          spans.push_back(ModulationSpan{static_cast<std::uint8_t>(t), state.isTremolo,
                                         state.startTick, e.tick, false, state.delay, state.rate,
                                         state.shape, state.depth});
          state.on = false;
        }
        if (!state.on) {
          state.on = true;
          state.isTremolo = tremolo;
          state.startTick = e.tick;
          state.delay = e.raw[0];
          state.rate = e.raw[1];
          state.shape = e.raw[2];
        } else {
          // Already on: the driver updates in place. Keep the span's start tick and its original
          // settings, which is what "the settings as of the start" means.
          state.delay = e.raw[0];
          state.rate = e.raw[1];
          state.shape = e.raw[2];
        }
      } else {
        // 0xB5 / 0xB9: depth on its own. It adjusts the open span and, on its own, does not open one -
        // a shape and a rate with no depth modulate nothing, which the player's tests assert.
        if (state.on && state.isTremolo == tremolo) state.depth = e.raw[0];
      }
    }
    if (state.on) {
      spans.push_back(ModulationSpan{static_cast<std::uint8_t>(t), state.isTremolo, state.startTick,
                                     lastTick, true, state.delay, state.rate, state.shape,
                                     state.depth});
    }
  }

  // Tick order, then track, so a caller drawing a track list gets each track's spans together and a
  // caller drawing a timeline gets them in time order without sorting again.
  std::stable_sort(spans.begin(), spans.end(),
                   [](const ModulationSpan& a, const ModulationSpan& b) {
                     if (a.startTick != b.startTick) return a.startTick < b.startTick;
                     return a.track < b.track;
                   });
  return spans;
}

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_MODULATION_H
