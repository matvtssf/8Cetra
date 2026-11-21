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
  schedule.lengthTicks = score.timing.lengthTicks;
  schedule.tempoMap = score.timing.tempoMap;
  schedule.meterMap = score.timing.meterMap;
  schedule.loop = score.timing.loop;
  schedule.echo = score.echo;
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
    track.panLfos = source.panLfos;
    track.slides = source.slides;
    track.envelopes = source.envelopes;

    const std::vector<hub::HubProgramChange> programs = sortedPrograms(source.programs);
    std::size_t nextProgram = 0;
    int currentProgram = -1;
    std::string currentInstrument;
    for (const hub::HubNote& note : source.notes) {
      // The assignment in force at the note: every change at or before its tick, latest wins. A change at the
      // SAME tick as the note already applies (the import convention: a ProgramChange lands before its note).
      while (nextProgram < programs.size() && programs[nextProgram].tick <= note.startTick) {
        currentProgram = programs[nextProgram].program;
        currentInstrument = programs[nextProgram].instrumentId;
        ++nextProgram;
      }
      ScheduleNote out;
      out.track = track.id;
      out.startTick = note.startTick;
      out.durationTicks = note.durationTicks;
      out.pitch = note.pitch;
      out.velocity = note.velocity;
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
