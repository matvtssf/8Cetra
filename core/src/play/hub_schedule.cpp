// Akao Sequencer — the hub -> playback plan (docs/189 P2c). See hub_schedule.h for the contract.

#include "akseq/play/hub_schedule.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <utility>

namespace akseq::play {
namespace {

// An ordered copy of the program timeline: a projection emits the source's event order, which is not promised
// to be tick order for every adapter, and the resolution below needs the "latest change at or before a tick"
// order. Sorting the copy never touches the document.
std::vector<hub::HubProgramChange> sortedPrograms(const std::vector<hub::HubProgramChange>& programs) {
  std::vector<hub::HubProgramChange> ordered = programs;
  std::stable_sort(ordered.begin(), ordered.end(),
                   [](const hub::HubProgramChange& a, const hub::HubProgramChange& b) {
                     return a.tick < b.tick;
                   });
  return ordered;
}

bool finite(double value) noexcept { return std::isfinite(value); }

}  // namespace

HubSchedule scheduleFromHub(const akseq::hub::HubScore& score) {
  HubSchedule schedule;
  schedule.sourceDriver = score.provenance.sourceDriver;
  schedule.ticksPerQuarter = score.timing.ticksPerQuarter > 0 ? score.timing.ticksPerQuarter : 48;
  schedule.velocitySquared = score.velocitySquared;
  schedule.lengthTicks = score.timing.lengthTicks;
  schedule.tempoMap = score.timing.tempoMap;
  schedule.meterMap = score.timing.meterMap;
  schedule.loop = score.timing.loop;
  schedule.echo = score.echo;
  schedule.noise = score.noise;
  schedule.pitchModulation = score.pitchModulation;
  schedule.instruments = score.instruments;
  schedule.samples = score.samples;
  // Instrument kind by id, built once: a note's percussion flag follows the instrument its program resolved to.
  std::unordered_map<std::string, hub::HubInstrument::Kind> instrumentKinds;
  for (const hub::HubInstrument& instrument : schedule.instruments) {
    instrumentKinds.emplace(instrument.id, instrument.kind);
  }
  const auto kindOfInstrument = [&instrumentKinds](const std::string& id) -> hub::HubInstrument::Kind {
    if (id.empty()) return hub::HubInstrument::Kind::Melodic;
    const auto found = instrumentKinds.find(id);
    return found == instrumentKinds.end() ? hub::HubInstrument::Kind::Melodic : found->second;
  };

  int notesWithInstrument = 0;
  int notesWithProgramOnly = 0;
  int notesWithoutProgram = 0;
  std::size_t totalNotes = 0;

  for (const hub::HubTrack& source : score.tracks) {
    ScheduleTrack track;
    track.id = source.id;
    track.name = source.name;
    track.voiceKind = source.voiceKind;
    track.percussion = source.voiceKind == "percussion";
    track.endTick = source.endTick;
    track.controls = source.controls;
    track.vibratos = source.vibratos;
    track.tremolos = source.tremolos;
    track.panLfos = source.panLfos;
    track.slides = source.slides;
    track.envelopes = source.envelopes;
    // THE RESONANT LOW-PASS LANE (2026-11-28): carried through like every other typed lane, so a hub that states
    // a filter (Impulse Tracker's Zxx, any future source) reaches the engine with no per-format code.
    track.filters = source.filters;
    track.priorities = source.priorities;

    const std::vector<hub::HubProgramChange> programs = sortedPrograms(source.programs);
    std::size_t nextProgram = 0;
    hub::HubProgramChange carried;  // the assignment in force before the tick being walked
    carried.program = -1;
    // SAME-TICK CHANGES ARE PER-NOTE, IN ORDER (2026-11-21, the FFX piano).
    //
    // A family may put a change immediately before EACH note at one tick: FFX's WD writes one 0xA1 per
    // note, and a stereo pair is two notes of the SAME key at the same tick, each followed by its own
    // region's program (102 In Zanarkand's chord at tick 156 is ten notes with ten changes). Resolving
    // every note at the tick to the LAST change - the old loop advanced past all of them before it built
    // the first note - made both halves of every pair sound the right-half sample (the user's "not the L
    // samples"), and gave a high note a low region's unity, which is heard as the wrong octave ("the high
    // notes are playing at the wrong octave"). The note order and the change order are both the source's
    // event order, so pairing them k-th to k-th reconstructs "a change lands before its note"; a tick with
    // fewer changes than notes keeps the last change for the remaining notes, which is the old behaviour
    // for the common one-change chord.
    for (std::size_t noteIndex = 0; noteIndex < source.notes.size();) {
      const std::int32_t tick = source.notes[noteIndex].startTick;
      std::size_t tickEnd = noteIndex;
      while (tickEnd < source.notes.size() && source.notes[tickEnd].startTick == tick) ++tickEnd;
      // Every change strictly before this tick is simply in force.
      while (nextProgram < programs.size() && programs[nextProgram].tick < tick) {
        carried = programs[nextProgram];
        ++nextProgram;
      }
      const std::size_t atTickBegin = nextProgram;
      std::size_t atTickEnd = atTickBegin;
      while (atTickEnd < programs.size() && programs[atTickEnd].tick == tick) ++atTickEnd;
      const std::size_t atTick = atTickEnd - atTickBegin;
      for (std::size_t i = noteIndex; i < tickEnd; ++i) {
        const hub::HubNote& note = source.notes[i];
        // k-th note <-> k-th change at this tick; past the changes, the last one governs (as it always did).
        const hub::HubProgramChange* assigned = nullptr;
        if (atTick > 0) {
          assigned = &programs[atTickBegin + std::min(i - noteIndex, atTick - 1)];
        } else if (carried.program >= 0 || !carried.instrumentId.empty()) {
          assigned = &carried;
        }
        const int currentProgram = assigned != nullptr ? assigned->program : -1;
        const std::string currentInstrument = assigned != nullptr ? assigned->instrumentId : std::string();
        ScheduleNote out;
        out.track = track.id;
        out.startTick = note.startTick;
        out.durationTicks = note.durationTicks;
        out.pitch = note.pitch;
        out.velocity = note.velocity;
        out.slurred = note.slurred;
        out.program = currentProgram;
        out.instrumentId = currentInstrument;
        // PERCUSSION IS A PROPERTY OF THE NOTE'S INSTRUMENT, NOT OF ITS TRACK (2026-11-21). JAS decides between the
        // melodic and percussion note-on by the program in force at that note (0xE4..0xEF is the drum table, docs/194
        // §194.25's Play_1shot_Perc), and a JAI track can change program mid-cue. Carrying one flag per track made
        // every note of a mixed track take the other branch: drum notes transposed by their key instead of sounding
        // at their kit's tuning, and melodic notes on a drum-flagged track losing their transpose - the user's "drum
        // kit sample pitches seem off". The track-level flag stays only as the display hint it always was.
        out.percussion = kindOfInstrument(currentInstrument) == hub::HubInstrument::Kind::Drum;
        track.notes.push_back(std::move(out));
        ++totalNotes;
        if (!currentInstrument.empty()) {
          ++notesWithInstrument;
        } else if (currentProgram >= 0) {
          ++notesWithProgramOnly;
        } else {
          ++notesWithoutProgram;
        }
      }
      // What a note after this tick inherits is the LAST change at this tick.
      if (atTick > 0) carried = programs[atTickEnd - 1];
      nextProgram = atTickEnd;
      noteIndex = tickEnd;
    }
    schedule.tracks.push_back(std::move(track));
  }

  schedule.report.push_back("hub schedule: " + std::to_string(schedule.tracks.size()) + " track(s), " +
                            std::to_string(totalNotes) + " note(s), " +
                            std::to_string(schedule.tempoMap.size()) + " tempo point(s), " +
                            std::to_string(schedule.meterMap.size()) + " meter point(s)");
  schedule.report.push_back("hub schedule: program resolution: " + std::to_string(notesWithInstrument) +
                            " note(s) resolve to an instrument id, " +
                            std::to_string(notesWithProgramOnly) +
                            " carry only a program number, " + std::to_string(notesWithoutProgram) +
                            " have no program assignment");
  if (notesWithoutProgram > 0) {
    schedule.report.push_back("hub schedule: " + std::to_string(notesWithoutProgram) +
                              " note(s) state no program; a target engine must use its own default instrument "
                              "(named, not invented)");
  }
  if (notesWithProgramOnly > 0) {
    schedule.report.push_back("hub schedule: " + std::to_string(notesWithProgramOnly) +
                              " note(s) carry a program number whose instrument identity the projection could "
                              "not resolve (a source family's program->bank mapping belongs to its bridge)");
  }
  return schedule;
}

bool validateHubSchedule(const HubSchedule& schedule, std::string* error) {
  const auto fail = [&](const std::string& sentence) {
    if (error != nullptr) *error = "hub schedule: " + sentence;
    return false;
  };
  if (schedule.ticksPerQuarter <= 0) return fail("ticksPerQuarter must be positive");
  if (schedule.lengthTicks < 0) return fail("lengthTicks is negative");
  if (schedule.loop.kind != hub::HubLoopKind::None && schedule.loop.endTick < schedule.loop.startTick) {
    return fail("loop end precedes its start");
  }
  for (std::size_t i = 0; i < schedule.tempoMap.size(); ++i) {
    if (i > 0 && schedule.tempoMap[i].tick < schedule.tempoMap[i - 1].tick) {
      return fail("tempo points are out of tick order");
    }
    if (!finite(schedule.tempoMap[i].bpm) || schedule.tempoMap[i].bpm <= 0.0) {
      return fail("a tempo point is not a positive finite BPM");
    }
  }
  for (std::size_t i = 1; i < schedule.meterMap.size(); ++i) {
    if (schedule.meterMap[i].tick < schedule.meterMap[i - 1].tick) {
      return fail("meter points are out of tick order");
    }
  }
  for (const ScheduleTrack& track : schedule.tracks) {
    std::int32_t previousStart = -1;
    for (const ScheduleNote& note : track.notes) {
      if (note.startTick < 0) return fail("a note starts before tick 0");
      if (note.durationTicks < 0) return fail("a note has a negative duration");
      if (!finite(note.pitch)) return fail("a note's pitch is not finite");
      if (!finite(note.velocity)) return fail("a note's velocity is not finite");
      if (note.startTick < previousStart) return fail("a track's notes are out of start-tick order");
      previousStart = note.startTick;
    }
  }
  if (error != nullptr) error->clear();
  return true;
}

}  // namespace akseq::play
