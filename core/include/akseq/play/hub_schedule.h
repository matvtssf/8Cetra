// Akao Sequencer — the hub -> playback plan (docs/189 P2c).
//
// WHAT THIS IS. The target-neutral form of a song, for an ENGINE to sound: notes in hub units (tick grid,
// MIDI-note+cents pitch, 0..1 velocity), the program/instrument each note resolves to, the level controls and
// typed effect lanes, the tempo/meter/loop, and the echo state. There is no AKAO opcode, no delta stream and no
// bank-articulation vocabulary in here: the plan is what the SELECTED output driver's playback engine reads,
// so the same plan can be realized by the PS1 SPU renderer today and by the S-DSP / N64 / software renderers as
// they land (docs/189 §189.2, D189-3).
//
// WHY IT EXISTS. Playback used to consume a `codec::akao::Sequence` baked for the target; that is the coupling
// docs/188 measured (M5: no output-driver choice exists between the canonical model and the Player). The plan
// is the seam: hub in, engine-agnostic events out. The native `Sequence` stays the export anchor, not the
// playback source.
//
// HONEST LIMITS, named in the plan's report rather than filled:
//   * per-note drum identity is a schema-v1 gap (docs/158 §158.5): a percussion track's notes are keys, not
//     pitches, and the whole track is flagged `percussion`; a mixed melodic/percussion track cannot be split;
//   * a note whose track has no program assignment carries `program = -1` and an empty instrument id — the
//     engine must use its default, and the report counts those notes;
//   * a program change's `instrumentId` may be empty when the projection could not resolve it (a source family
//     whose program->bank identity belongs to its playback bridge); the number is still carried.
//
// The plan is a VALUE COPY of the hub's material: it is built when a load needs a new engine plan and handed to
// the renderer, which never mutates the document.

#ifndef AKSEQ_PLAY_HUB_SCHEDULE_H
#define AKSEQ_PLAY_HUB_SCHEDULE_H

#include "akseq/hub/hub_score.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akseq::play {

// ONE NOTE AS AN ENGINE RECEIVES IT. `track` is the hub track id; `program`/`instrumentId` are the assignment
// in force at `startTick` (the program timeline applies at its own tick, before any note at that tick — the
// AKAO/import convention the model already uses).
struct ScheduleNote {
  int track = 0;
  std::int32_t startTick = 0;
  std::int32_t durationTicks = 0;
  double pitch = 60.0;    // MIDI note + cents
  double velocity = 1.0;  // 0..1, the hub's unit
  int program = -1;       // -1 = the track states no program at this note
  std::string instrumentId;  // namespaced hub id, "" when unresolved or not stated
  bool percussion = false;   // the whole track's voice kind (per-note identity is a named gap)
  // HUB NOTE -> ENGINE: the note connects to the sounding note before it instead of retriggering
  // (HubNote::slurred). The Player has always honoured this through the model's 0xCC/0xCD cues; the
  // native engines read the plan and therefore need the same fact carried on the note itself.
  bool slurred = false;
};

struct ScheduleTrack {
  int id = 0;
  std::string name;
  std::string voiceKind = "melodic";
  bool percussion = false;
  std::int32_t endTick = 0;
  std::vector<ScheduleNote> notes;
  std::vector<hub::HubControlPoint> controls;
  std::vector<hub::HubVibrato> vibratos;
  std::vector<hub::HubTremolo> tremolos;
  std::vector<hub::HubPanLfo> panLfos;
  std::vector<hub::HubPitchSlide> slides;
  std::vector<hub::HubAdsrLane> envelopes;
  // THE RESONANT LOW-PASS LANE (2026-11-28): carried straight from the hub, so a source that states a filter
  // sounds without any per-format code in the engine.
  std::vector<hub::HubFilterPoint> filters;
  // THE NOTE-ALLOCATION PRIORITY LANE (2026-12-18, docs/200 §200.17): source channel notePriority (sounding)
  // and release priority (released/decaying), carried straight from the hub into the engine's pool allocator.
  std::vector<hub::HubPriorityPoint> priorities;
};

struct HubSchedule {
  std::string sourceDriver;
  std::int32_t ticksPerQuarter = 48;
  std::int32_t lengthTicks = 0;
  std::vector<hub::HubTempoPoint> tempoMap;
  std::vector<hub::HubMeterPoint> meterMap;
  hub::HubLoop loop;
  // The source's velocity-to-gain law, carried from the hub: true = square HubNote::velocity before gain.
  bool velocitySquared = false;
  std::optional<hub::HubEchoState> echo;
  std::optional<hub::HubNoiseState> noise;
  std::optional<hub::HubPitchModState> pitchModulation;
  std::vector<ScheduleTrack> tracks;
  // THE MATERIAL the engine must sound: instruments/samples in the hub's own identities and SOURCE encodings
  // (`HubSample::encoding`). A renderer decodes the encodings it can sound and converts only what it cannot
  // (docs/189 D189-4); the plan never converts on the hub's behalf.
  std::vector<hub::HubInstrument> instruments;
  std::vector<hub::HubSample> samples;
  std::vector<std::string> report;  // what resolved, what did not, deterministic order
};

// Build the plan. Pure: the hub is read, nothing is mutated, and the report is deterministic. Notes keep the
// hub's order (a projection is expected to emit them in start order; `validateHubSchedule` refuses an
// out-of-order plan rather than silently re-ordering the music).
[[nodiscard]] HubSchedule scheduleFromHub(const akseq::hub::HubScore& score);

// The plan's structural contract: positive PPQN, non-negative ticks/durations/loop bounds, finite pitch and
// velocity, notes non-decreasing in start tick per track, tempo/meter maps sorted. On failure `error` names the
// first offending field; the caller refuses the plan rather than rendering a half-valid one.
[[nodiscard]] bool validateHubSchedule(const HubSchedule& schedule, std::string* error = nullptr);

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_HUB_SCHEDULE_H
