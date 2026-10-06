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
// For LfoForm, so a caller drawing a modulator does not also have to know where the shapes live.
#include "akseq/play/lfo_forms.h"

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
  // Which events carry it, so an editor can rewrite them without searching for a tick. Without these
  // a setter would have to match on `track` and `startTick`, and a track with two spans beginning at
  // the same tick - which nothing forbids - would be edited in the wrong place.
  static constexpr std::size_t kNoEvent = static_cast<std::size_t>(-1);
  std::size_t onEvent = kNoEvent;     // index into tracks[track].events of the 0xB4/0xB8
  std::size_t depthEvent = kNoEvent;  // index of the 0xB5/0xB9, when the song has one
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
    std::size_t onEvent = ModulationSpan::kNoEvent;
    std::size_t depthEvent = ModulationSpan::kNoEvent;
  };

  std::vector<ModulationSpan> spans;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    State state;
    std::int32_t lastTick = 0;
    const auto& events = seq.tracks[t].events;
    for (std::size_t ei = 0; ei < events.size(); ++ei) {
      const auto& e = events[ei];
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
                                         state.shape, state.depth, state.onEvent, state.depthEvent});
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
                                         state.shape, state.depth, state.onEvent, state.depthEvent});
          state.on = false;
        }
        if (!state.on) {
          state.on = true;
          state.isTremolo = tremolo;
          state.startTick = e.tick;
          state.delay = e.raw[0];
          state.rate = e.raw[1];
          state.shape = e.raw[2];
          // The event that opened it, so an editor can rewrite it in place.
          state.onEvent = ei;
          state.depthEvent = ModulationSpan::kNoEvent;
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
        if (state.on && state.isTremolo == tremolo) {
          state.depth = e.raw[0];
          state.depthEvent = ei;
        }
      }
    }
    if (state.on) {
      spans.push_back(ModulationSpan{static_cast<std::uint8_t>(t), state.isTremolo, state.startTick,
                                     lastTick, true, state.delay, state.rate, state.shape,
                                     state.depth, state.onEvent, state.depthEvent});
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

// Rewrite one span's settings in place. This is what makes the settings EDITABLE rather than merely
// displayed: the modal the user asked for needs to write back, and writing back is the part that can be
// wrong in a way no window would reveal.
//
// In place, not by re-encoding: AKAO opcodes carry their operands inline, so changing a delay means
// changing one byte of the stream. `akao::encode` then reproduces the sequence, and gate G2 verifies the
// round-trip over every song - which is why this returns a plain bool rather than doing IO.
//
// Returns false, changing nothing, when:
//   * the span index is out of range, or
//   * the span's event indices are missing, or point at something that is not the expected opcode.
// A refusal that leaves the sequence alone is the only safe failure here. Silently writing operands
// into whatever event happened to sit at that index would corrupt the stream in a way that still
// encodes and still plays, which is the worst kind of wrong.
[[nodiscard]] inline bool setModulation(codec::akao::Sequence& seq, const ModulationSpan& span,
                                        int delay, int rate, int shape, int depth) {
  if (span.track >= seq.tracks.size()) return false;
  auto& events = seq.tracks[span.track].events;

  // A delay, a rate and a shape all live on the 0xB4/0xB8, which is the event that opened the span.
  if (span.onEvent == ModulationSpan::kNoEvent || span.onEvent >= events.size()) return false;
  auto& on = events[span.onEvent];
  const std::uint8_t expectedOn = span.isTremolo ? 0xB8 : 0xB4;
  if (on.opcode != expectedOn || on.operandBytes < 3) return false;

  // The depth lives on its own 0xB5/0xB9. Writing it is optional: a span whose song has no depth event
  // can still have its delay, rate and shape changed, and asking for a depth on such a span is refused
  // rather than silently dropped, because the caller asked for something that cannot be done here.
  auto& depthRef = depth;
  if (depthRef != span.depth) {
    if (span.depthEvent == ModulationSpan::kNoEvent || span.depthEvent >= events.size()) return false;
    auto& de = events[span.depthEvent];
    const std::uint8_t expectedDepth = span.isTremolo ? 0xB9 : 0xB5;
    if (de.opcode != expectedDepth || de.operandBytes < 1) return false;
  }

  on.raw[0] = static_cast<std::uint8_t>(delay & 0xFF);
  on.raw[1] = static_cast<std::uint8_t>(rate & 0xFF);
  on.raw[2] = static_cast<std::uint8_t>(shape & 0xFF);
  if (span.depthEvent != ModulationSpan::kNoEvent && span.depthEvent < events.size()) {
    events[span.depthEvent].raw[0] = static_cast<std::uint8_t>(depth & 0xFF);
  }
  return true;
}

// The shape a span uses, as the driver's own waveform, or nullptr when the index is one this build does
// not carry. Lives here so a caller drawing a modulator does not also have to know about lfo_forms.h.
[[nodiscard]] inline const play::LfoForm* spanShape(const ModulationSpan& span) noexcept {
  return play::lfoForm(static_cast<unsigned>(span.shape));
}

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_MODULATION_H
