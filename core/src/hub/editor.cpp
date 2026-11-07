// Akao Sequencer — the hub edit primitives (docs/158 Phase 2, docs/159 §159.3.1).
//
// See the header for the contract. The rules implemented here, in the order the file reads:
//   * nothing throws, nothing clamps: an out-of-range request is refused with a sentence;
//   * note/control lists stay in canonical start-tick order after every edit;
//   * a lane family's removal is the editor half of "delete this effect tab";
//   * the song-level echo and the per-track reverb-send lane are separate facts;
//   * a hub edit stales the native anchor only when one exists.

#include "akseq/hub/editor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace akseq::hub {
namespace {

HubTrack* trackAt(HubScore& score, int trackIndex) {
  if (trackIndex < 0 || trackIndex >= static_cast<int>(score.tracks.size())) return nullptr;
  return &score.tracks[static_cast<std::size_t>(trackIndex)];
}

HubNote* noteAt(HubScore& score, int trackIndex, std::size_t noteIndex) {
  HubTrack* track = trackAt(score, trackIndex);
  if (track == nullptr || noteIndex >= track->notes.size()) return nullptr;
  return &track->notes[noteIndex];
}

bool finite(double value) { return std::isfinite(value); }

void sortNotes(HubTrack* track) {
  std::stable_sort(track->notes.begin(), track->notes.end(),
                   [](const HubNote& a, const HubNote& b) { return a.startTick < b.startTick; });
}

void sortControls(HubTrack* track) {
  std::stable_sort(track->controls.begin(), track->controls.end(),
                   [](const HubControlPoint& a, const HubControlPoint& b) { return a.tick < b.tick; });
}

bool valueInRange(HubLevelParam param, double value) noexcept {
  if (!std::isfinite(value)) return false;
  if (param == HubLevelParam::Pan) return value >= -1.0 && value <= 1.0;
  return value >= 0.0 && value <= 1.0;  // volume / expression / reverb send
}

const char* paramName(HubLevelParam param) noexcept {
  switch (param) {
    case HubLevelParam::Volume: return "volume";
    case HubLevelParam::Expression: return "expression";
    case HubLevelParam::Pan: return "pan";
    case HubLevelParam::ReverbSend: return "reverb_send";
  }
  return "control";
}

}  // namespace

bool validateHubScore(const HubScore& score, std::string* error) {
  const auto reject = [error](const std::string& reason) {
    if (error != nullptr) *error = reason;
    return false;
  };
  if (score.timing.ticksPerQuarter <= 0) return reject("timing: ticks_per_quarter must be positive");
  if (score.timing.lengthTicks < 0) return reject("timing: length_ticks must not be negative");
  for (const HubTempoPoint& tempo : score.timing.tempoMap) {
    if (tempo.tick < 0 || !finite(tempo.bpm) || tempo.bpm <= 0.0) {
      return reject("timing: a tempo point is negative or non-positive");
    }
  }
  for (const HubMeterPoint& meter : score.timing.meterMap) {
    if (meter.tick < 0 || meter.numerator <= 0 || meter.denominator <= 0) {
      return reject("timing: a meter point is negative or non-positive");
    }
  }
  if (score.timing.loop.kind != HubLoopKind::None &&
      score.timing.loop.startTick > score.timing.loop.endTick) {
    return reject("timing: loop start is after loop end");
  }
  for (std::size_t trackIndex = 0; trackIndex < score.tracks.size(); ++trackIndex) {
    const HubTrack& track = score.tracks[trackIndex];
    const std::string where = "track " + std::to_string(trackIndex);
    if (track.endTick < 0) return reject(where + ": end_tick is negative");
    for (std::size_t noteIndex = 0; noteIndex < track.notes.size(); ++noteIndex) {
      const HubNote& note = track.notes[noteIndex];
      if (note.startTick < 0) return reject(where + ": a note starts before tick 0");
      if (note.durationTicks <= 0) return reject(where + ": a note has a non-positive duration");
      if (!finite(note.pitch) || note.pitch < 0.0 || note.pitch > 191.0) {
        return reject(where + ": a note pitch is outside the source model's 0..191 key range");
      }
      if (!finite(note.velocity) || note.velocity < 0.0 || note.velocity > 1.0) {
        return reject(where + ": a note velocity is outside 0..1");
      }
    }
    for (const HubControlPoint& control : track.controls) {
      if (control.tick < 0) return reject(where + ": a control point is before tick 0");
      if (!valueInRange(control.param, control.value)) {
        return reject(where + ": control '" + paramName(control.param) + "' is out of its range");
      }
      if (control.fadeTicks < 0) return reject(where + ": a control fade length is negative");
    }
    for (const HubVibrato& vibrato : track.vibratos) {
      if (vibrato.tick < 0) return reject(where + ": a vibrato point is before tick 0");
    }
    for (const HubPitchSlide& slide : track.slides) {
      if (slide.tick < 0 || slide.durationTicks < 0) {
        return reject(where + ": a pitch slide has a negative tick or duration");
      }
    }
    for (const HubAdsrLane& envelope : track.envelopes) {
      if (envelope.tick < 0) return reject(where + ": an envelope point is before tick 0");
    }
  }
  if (score.echo.has_value()) {
    const HubEchoState& echo = *score.echo;
    if (echo.delayUnits16Ms < 0 || echo.delayUnits16Ms > 15) {
      return reject("echo: delay_units_16ms is outside 0..15");
    }
    if (!finite(echo.volume) || echo.volume < 0.0 || echo.volume > 1.0) {
      return reject("echo: volume is outside 0..1");
    }
  }
  for (const HubSample& sample : score.samples) {
    if (sample.sampleRate == 0) return reject("bank: a sample has a zero rate");
    // A sample root key is not range-checked: a driver's bank row may state a root outside 0..127 and the
    // projection carries it as the source stated it (docs/154 D-hub-2 keeps source values unrenumbered).
  }
  for (const HubInstrument& instrument : score.instruments) {
    for (const HubRegion& region : instrument.regions) {
      if (region.lowKey < 0 || region.highKey > 127 || region.lowKey > region.highKey) {
        return reject("bank: an instrument region is invalid");
      }
    }
  }
  if (error != nullptr) error->clear();
  return true;
}

HubEditResult moveNote(HubScore& score, int trackIndex, std::size_t noteIndex, std::int32_t startTick) {
  HubNote* note = noteAt(score, trackIndex, noteIndex);
  if (note == nullptr) return {false, "note: no such note (track " + std::to_string(trackIndex) +
                                           ", note " + std::to_string(noteIndex) + ")"};
  if (startTick < 0) return {false, "note: a note cannot start before tick 0"};
  note->startTick = startTick;
  sortNotes(trackAt(score, trackIndex));
  return {true, {}};
}

HubEditResult setNotePitch(HubScore& score, int trackIndex, std::size_t noteIndex, double pitch) {
  HubNote* note = noteAt(score, trackIndex, noteIndex);
  if (note == nullptr) return {false, "note: no such note"};
  if (!finite(pitch) || pitch < 0.0 || pitch > 127.0) {
    return {false, "note: pitch is outside the hub's 0..127 MIDI range"};
  }
  note->pitch = pitch;
  return {true, {}};
}

HubEditResult setNoteDuration(HubScore& score, int trackIndex, std::size_t noteIndex,
                              std::int32_t durationTicks) {
  HubNote* note = noteAt(score, trackIndex, noteIndex);
  if (note == nullptr) return {false, "note: no such note"};
  if (durationTicks <= 0) return {false, "note: duration must be positive"};
  note->durationTicks = durationTicks;
  return {true, {}};
}

HubEditResult setNoteVelocity(HubScore& score, int trackIndex, std::size_t noteIndex, double velocity) {
  HubNote* note = noteAt(score, trackIndex, noteIndex);
  if (note == nullptr) return {false, "note: no such note"};
  if (!finite(velocity) || velocity < 0.0 || velocity > 1.0) {
    return {false, "note: velocity is outside 0..1"};
  }
  note->velocity = velocity;
  return {true, {}};
}

HubEditResult setControl(HubScore& score, int trackIndex, HubLevelParam param, std::int32_t tick,
                         double value, int fadeTicks) {
  HubTrack* track = trackAt(score, trackIndex);
  if (track == nullptr) return {false, "control: no such track"};
  if (tick < 0) return {false, "control: a control point cannot be before tick 0"};
  if (!valueInRange(param, value)) {
    return {false, std::string("control: '") + paramName(param) + "' value is out of its range"};
  }
  if (fadeTicks < 0) return {false, "control: a fade length cannot be negative"};
  for (HubControlPoint& control : track->controls) {
    if (control.param == param && control.tick == tick) {
      control.value = value;
      control.fadeTicks = fadeTicks;
      return {true, {}};
    }
  }
  HubControlPoint control;
  control.tick = tick;
  control.param = param;
  control.value = value;
  control.fadeTicks = fadeTicks;
  track->controls.push_back(control);
  sortControls(track);
  return {true, {}};
}

HubEditResult removeControlAt(HubScore& score, int trackIndex, HubLevelParam param, std::int32_t tick) {
  HubTrack* track = trackAt(score, trackIndex);
  if (track == nullptr) return {false, "control: no such track"};
  const auto at = std::find_if(track->controls.begin(), track->controls.end(),
                               [param, tick](const HubControlPoint& control) {
                                 return control.param == param && control.tick == tick;
                               });
  if (at == track->controls.end()) {
    return {false, std::string("control: no '") + paramName(param) + "' point at tick " +
                       std::to_string(tick)};
  }
  track->controls.erase(at);
  return {true, {}};
}

std::size_t removeControlFamily(HubScore& score, int trackIndex, HubLevelParam param) {
  HubTrack* track = trackAt(score, trackIndex);
  if (track == nullptr) return 0;
  const auto before = track->controls.size();
  track->controls.erase(std::remove_if(track->controls.begin(), track->controls.end(),
                                       [param](const HubControlPoint& control) {
                                         return control.param == param;
                                       }),
                        track->controls.end());
  return before - track->controls.size();
}

std::size_t removeVibratoLane(HubScore& score, int trackIndex) {
  HubTrack* track = trackAt(score, trackIndex);
  if (track == nullptr) return 0;
  const std::size_t count = track->vibratos.size();
  track->vibratos.clear();
  return count;
}

std::size_t removeSlideLane(HubScore& score, int trackIndex) {
  HubTrack* track = trackAt(score, trackIndex);
  if (track == nullptr) return 0;
  const std::size_t count = track->slides.size();
  track->slides.clear();
  return count;
}

std::size_t removeEnvelopeLane(HubScore& score, int trackIndex) {
  HubTrack* track = trackAt(score, trackIndex);
  if (track == nullptr) return 0;
  const std::size_t count = track->envelopes.size();
  track->envelopes.clear();
  return count;
}

HubEditResult setEchoEnabled(HubScore& score, bool enabled) {
  if (!score.echo.has_value()) {
    if (!enabled) return {true, {}};  // nothing to disable
    HubEchoState echo;
    echo.enabled = true;
    echo.source = "hub editor";
    score.echo = echo;
    return {true, {}};
  }
  score.echo->enabled = enabled;
  return {true, {}};
}

std::size_t clearEcho(HubScore& score) {
  if (!score.echo.has_value()) return 0;
  score.echo.reset();
  return 1;
}

void HubDocumentState::markEdited() noexcept {
  if (hasNativeAnchor) nativeStale = true;
}

bool HubDocumentState::canExportNativeByteExact() const noexcept {
  return hasNativeAnchor && !nativeStale;
}

}  // namespace akseq::hub
