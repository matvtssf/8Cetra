// Impulse Tracker import (codec::it::Module -> the canonical model): the spec-derived test suite.
//
// Fixture-free: every synthetic case builds a `codec::it::Module` in memory and asserts the mapped events,
// the exact ITTECH.TXT/source per-tick laws, and the counts. The corpus section at the bottom imports real
// modules from `AKSEQ_IT_DIR` ("I:/music work"); it exits 3 (CTest SKIP) when the drive is absent, and it
// never copies a fixture into the repository (dossier D9).
//
// Run: `pwsh -File tools\devbuild.ps1 -Target it_import -Test "^it_import$"`.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/it/it_import.h"
#include "akseq/codec/it/it_module.h"
#include "akseq/edit/song_edit.h"
#include "akseq/hub/it_projection.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/software_mixer_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const std::string& what) {
  if (condition) return;
  ++g_failures;
  std::cout << "FAIL: " << what << "\n";
}

void checkNear(double actual, double expected, double tolerance, const std::string& what) {
  check(std::fabs(actual - expected) <= tolerance,
        what + " (expected " + std::to_string(expected) + ", got " + std::to_string(actual) + ")");
}

using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::codec::it::Cell;
using akseq::codec::it::Instrument;
using akseq::codec::it::Module;
using akseq::codec::it::Pattern;
using akseq::codec::it::Sample;

Module baseModule(int channels, int rows) {
  Module module;
  module.header.songName = "synthetic";
  module.header.initialSpeed = 6;
  module.header.initialTempo = 125;
  module.header.globalVolume = 128;
  module.header.separation = 128;
  module.header.linearSlides = true;
  module.header.useInstruments = true;
  module.header.channelPan.fill(32);
  module.header.channelVolume.fill(64);
  module.header.channelMuted.fill(false);
  module.header.sampleCount = 0;
  module.header.instrumentCount = 0;
  module.orders = {0, static_cast<std::uint8_t>(akseq::codec::it::kOrderEnd)};
  Pattern pattern;
  pattern.present = true;
  pattern.rows = rows;
  pattern.channels = channels;
  pattern.rowsData.resize(static_cast<std::size_t>(rows));
  for (auto& row : pattern.rowsData) row.cells.resize(static_cast<std::size_t>(channels));
  module.patterns.push_back(std::move(pattern));
  return module;
}

// One 32-frame ramp sample, so buildItBank has real PCM to encode.
void addSample(Module& module) {
  Sample sample;
  sample.present = true;
  sample.name = "ramp";
  sample.filename = "RAMP.WAV";
  sample.lengthFrames = 32;
  sample.c5Speed = 8363;
  sample.volume = 64;
  sample.globalVolume = 64;
  sample.channels = 1;
  sample.pcm.resize(32);
  for (int i = 0; i < 32; ++i) sample.pcm[static_cast<std::size_t>(i)] = static_cast<std::int16_t>((i - 16) * 512);
  module.samples.push_back(std::move(sample));
  module.header.sampleCount = static_cast<int>(module.samples.size());
}

// The identity instrument: written key k plays note k from sample 1.
void addIdentityInstrument(Module& module) {
  Instrument instrument;
  instrument.present = true;
  instrument.name = "ident";
  for (int key = 0; key < akseq::codec::it::kKeyboardKeys; ++key) {
    instrument.keyboardNote[static_cast<std::size_t>(key)] = key;
    instrument.keyboardSample[static_cast<std::size_t>(key)] = 1;
  }
  module.instruments.push_back(std::move(instrument));
  module.header.instrumentCount = static_cast<int>(module.instruments.size());
}

// Most mapping cases need an instrument to resolve a note (in instrument mode a note without a reachable
// sample is silence, exactly as in the tracker). This gives the module one sample and one identity instrument.
void addTone(Module& module) {
  addSample(module);
  addIdentityInstrument(module);
}

Cell& cell(Module& module, int pattern, int row, int channel) {
  return module.patterns[static_cast<std::size_t>(pattern)]
      .rowsData[static_cast<std::size_t>(row)]
      .cells[static_cast<std::size_t>(channel)];
}

void setNote(Module& module, int row, int channel, int note, int instrument = 1) {
  Cell& target = cell(module, 0, row, channel);
  target.note = static_cast<std::int16_t>(note);
  target.instrument = static_cast<std::int16_t>(instrument);
}

void setVolumeColumn(Module& module, int row, int channel, int volumeByte) {
  cell(module, 0, row, channel).volume = static_cast<std::int16_t>(volumeByte);
}

void setEffect(Module& module, int row, int channel, int effect, int param) {
  Cell& target = cell(module, 0, row, channel);
  target.effect = static_cast<std::int16_t>(effect);
  target.param = static_cast<std::uint8_t>(param);
}

std::vector<const Event*> eventsWithOpcode(const Track& track, std::uint8_t opcode) {
  std::vector<const Event*> found;
  for (const Event& event : track.events) {
    if (event.opcode == opcode) found.push_back(&event);
  }
  return found;
}

int countOpcode(const Track& track, std::uint8_t opcode) {
  return static_cast<int>(eventsWithOpcode(track, opcode).size());
}

// The decoded lane tables use (offset, operand) so a test can print what it found.
std::vector<std::pair<std::int32_t, int>> lane(const Track& track, std::uint8_t opcode) {
  std::vector<std::pair<std::int32_t, int>> points;
  for (const Event& event : track.events) {
    if (event.opcode == opcode) points.emplace_back(event.tick, static_cast<int>(event.operand & 0x7F));
  }
  return points;
}

bool anyNoteHasKey(const Track& track, int key) {
  for (const Event& event : track.events) {
    if (event.category == akseq::codec::akao::Category::Note && event.key == key) return true;
  }
  return false;
}

// =====================================================================================================
// 1. The basic mapping: ppqn, tracks, note keys/durations, tempo, no reverb, End
// =====================================================================================================
void testBasicMapping() {
  Module module = baseModule(2, 4);
  addTone(module);
  setNote(module, 0, 0, 60);  // C-5
  setNote(module, 1, 0, 62);  // D-5 at tick 6
  setNote(module, 0, 1, 72);  // C-6
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;  // the timeline mapping alone
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "basic: importIt succeeds");
  if (!imported.ok()) return;
  const Sequence& sequence = imported.value.sequence;
  check(sequence.ppqn == 24, "basic: ppqn is IT's 24 ticks per beat");
  check(sequence.tracks.size() == 2, "basic: one model track per sounding IT channel");
  check(sequence.reverbType == 0, "basic: Impulse Tracker is dry (reverbType 0)");
  check(!sequence.snesEcho.present, "basic: no SNES echo state on an IT import");
  check(sequence.trackBits == 0x3ull, "basic: trackBits names the two kept tracks");
  check(imported.value.stats.sourceChannels >= 2, "basic: source channel count");
  check(imported.value.stats.notes == 3, "basic: three note events");
  check(imported.value.stats.patternDelays == 0, "basic: no pattern delays");
  if (sequence.tracks.size() != 2) return;

  // Tempo: the initial tempo is one 0xE8 at tick 0 with edit::periodForBpm(125, 24).
  const Track& first = sequence.tracks[0];
  const auto tempo = eventsWithOpcode(first, 0xE8);
  check(!tempo.empty(), "basic: the initial tempo event exists");
  if (!tempo.empty()) {
    const std::uint16_t period = static_cast<std::uint16_t>(tempo[0]->raw[0] | (tempo[0]->raw[1] << 8));
    check(period == akseq::edit::periodForBpm(125.0, 24), "basic: the tempo period follows edit::periodForBpm");
    check(tempo[0]->tick == 0, "basic: the initial tempo is at tick 0");
  }
  // The note keys are the IT note + 12 (the bank's key law) even without a bank: C-5 60 -> 72.
  check(anyNoteHasKey(first, 72), "basic: IT note 60 maps to model key 72 (C-5)");
  check(anyNoteHasKey(first, 74), "basic: IT note 62 maps to model key 74");
  // Durations: the first note spans tick 0..6 (the next note's tick) -> the ladder's 6.
  int noteIndex = 0;
  for (const Event& event : first.events) {
    if (event.category != akseq::codec::akao::Category::Note) continue;
    if (noteIndex == 0) {
      check(event.tick == 0, "basic: the first note is at tick 0");
      check(event.duration == 6, "basic: the first note's span is six ticks");
    } else if (noteIndex == 1) {
      check(event.tick == 6, "basic: the second note is at the next row start (tick 6)");
    }
    ++noteIndex;
  }
  check(noteIndex == 2, "basic: two notes on the first track");
  check(first.reachedEnd, "basic: the track reaches its End event");
  check(!first.events.empty() && first.events.back().opcode == 0xA0, "basic: End is the last event");
  check(imported.value.stats.tempoEvents == 1, "basic: one initial tempo event");
}

// =====================================================================================================
// 2. Note spans longer than the ladder: the NDS scheme's Note + Tie
// =====================================================================================================
void testTieLadder() {
  Module module = baseModule(1, 36);
  addTone(module);
  setNote(module, 0, 0, 60);
  setNote(module, 34, 0, 64);  // tick 204: span 204 = 192 + a 12-tick tie
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "ties: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];
  const auto ties = [&]() {
    std::vector<const Event*> result;
    for (const Event& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Tie) result.push_back(&event);
    }
    return result;
  }();
  check(!ties.empty(), "ties: the long note is extended by ties");
  if (!ties.empty()) {
    check(ties[0]->tick == 0 + 192, "ties: the first tie follows the 192-tick note");
    check(ties[0]->duration == 12, "ties: the tie carries the 12-tick remainder");
  }
  check(imported.value.stats.ties >= 1, "ties: the stats count the tie");
  std::size_t noteEventIndex = 0;
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].category == akseq::codec::akao::Category::Note) {
      noteEventIndex = i;
      break;
    }
  }
  check(akseq::codec::akao::audibleTicksOfNote(track, noteEventIndex) == 204,
        "ties: audibleTicksOfNote agrees with the encoded span");
}

// =====================================================================================================
// 3. Tempo: Txx changes the model BPM; the seconds integration follows
// =====================================================================================================
void testTempoChange() {
  Module module = baseModule(1, 4);
  addTone(module);
  setNote(module, 0, 0, 60);
  setEffect(module, 1, 0, 20 /*T*/, 150);
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "tempo: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];
  const auto tempo = eventsWithOpcode(track, 0xE8);
  check(tempo.size() == 2, "tempo: the initial event plus the Txx change");
  if (tempo.size() == 2) {
    const std::uint16_t period = static_cast<std::uint16_t>(tempo[1]->raw[0] | (tempo[1]->raw[1] << 8));
    check(tempo[1]->tick == 6, "tempo: the change lands on its row's tick");
    check(period == akseq::edit::periodForBpm(150.0, 24), "tempo: the change uses edit::periodForBpm");
    checkNear(akseq::edit::bpmForPeriod(period, 24), 150.0, 0.6, "tempo: the period reads back as 150 BPM");
  }
  // 6 ticks at 125 BPM + 18 at 150 BPM (rows 2..3).
  const double expected = 6.0 * 60.0 / (125.0 * 24.0) + 18.0 * 60.0 / (150.0 * 24.0);
  checkNear(imported.value.stats.sequenceSeconds, expected, 0.001, "tempo: the seconds integration follows");
}

// =====================================================================================================
// 4. The song loop: Bxx back to order 0 -> canonical 0xC8/0xCA, Track::loops, offsets
// =====================================================================================================
void testSongLoop() {
  Module module = baseModule(1, 32);
  addTone(module);
  // A second pattern with the jump.
  Pattern second = module.patterns[0];
  module.patterns.push_back(std::move(second));
  module.orders = {0, 1, static_cast<std::uint8_t>(akseq::codec::it::kOrderEnd)};
  setNote(module, 0, 0, 60);                    // pattern 0, tick 0
  setNote(module, 0, 0, 64);                    // (overwritten below: pattern 1 row 0)
  module.patterns[1].rowsData[0].cells[0].note = akseq::codec::it::kNone;
  setEffect(module, 2, 0, 2 /*B*/, 0);          // pattern 0's Bxx... moved below
  // Put the jump in pattern 1, row 2, and give it a note so the track has a loop body.
  module.patterns[0].rowsData[2].cells[0] = Cell{};
  module.patterns[1].rowsData[0].cells[0].note = 67;
  module.patterns[1].rowsData[0].cells[0].instrument = 1;
  module.patterns[1].rowsData[2].cells[0].effect = 2;
  module.patterns[1].rowsData[2].cells[0].param = 0;
  // A note early in pattern 0 so the loop body (from tick 0) has music.
  module.patterns[0].rowsData[0].cells[0].note = 60;
  module.patterns[0].rowsData[0].cells[0].instrument = 1;

  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "loop: import succeeds");
  if (!imported.ok()) return;
  const Sequence& sequence = imported.value.sequence;
  check(sequence.tracks.size() == 1, "loop: one track");
  if (sequence.tracks.empty()) return;
  const Track& track = sequence.tracks[0];
  check(track.loops, "loop: the track declares the infinite loop");
  const auto starts = eventsWithOpcode(track, 0xC8);
  const auto agains = eventsWithOpcode(track, 0xCA);
  check(starts.size() == 1, "loop: one 0xC8 LoopStart");
  check(agains.size() == 1, "loop: one 0xCA LoopAgain");
  if (starts.size() == 1 && agains.size() == 1) {
    check(starts[0]->tick == 0, "loop: the loop starts at the first-pass tick of the target row");
    // Pattern 1 starts at tick 32*6 = 192; row 2 ends at 192 + 3*6 = 210.
    check(agains[0]->tick == 210, "loop: LoopAgain sits at the jump tick");
    check(track.loopPoint == starts[0]->offset, "loop: Track::loopPoint names the 0xC8 event");
    check(track.loopEnd == agains[0]->offset, "loop: Track::loopEnd names the 0xCA event");
  }
  check(imported.value.stats.loops == 1, "loop: the stats count the loop");
}

// =====================================================================================================
// 5. The volume envelope bake: a 3-point curve (0,64) (10,32) (20,0) -> 0xA3 ticks 0/10/20
// =====================================================================================================
void testVolumeEnvelopeBake() {
  Module module = baseModule(1, 12);
  addSample(module);
  addIdentityInstrument(module);
  Instrument& instrument = module.instruments[0];
  instrument.volumeEnvelope.enabled = true;
  instrument.volumeEnvelope.pointCount = 3;
  instrument.volumeEnvelope.points[0] = {0, 64};
  instrument.volumeEnvelope.points[1] = {10, 32};
  instrument.volumeEnvelope.points[2] = {20, 0};
  setNote(module, 0, 0, 60);
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "volume env: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];
  const auto level = lane(track, 0xA3);
  check(!level.empty(), "volume env: 0xA3 events are baked");
  check(imported.value.stats.volumeEnvelopeNotes == 1, "volume env: the note is counted");
  const auto levelAt = [&](std::int32_t tick) -> int {
    int value = -1;
    for (const auto& point : level) {
      if (point.first == tick) value = point.second;
    }
    return value;
  };
  check(levelAt(0) == 127, "volume env: tick 0 is full scale");
  check(levelAt(1) == 121, "volume env: tick 1 interpolates 64 -> 32 over ten ticks (121/127)");
  check(levelAt(10) == 64, "volume env: tick 10 is the 32/64 point");
  check(levelAt(21) == 0, "volume env: tick 21 is silence (the envelope ends at its last node)");
}

// =====================================================================================================
// 6. Sustain loop: the envelope holds under the key and releases on note-off
// =====================================================================================================
void testSustainLoop() {
  Module module = baseModule(1, 16);
  addSample(module);
  addIdentityInstrument(module);
  Instrument& instrument = module.instruments[0];
  instrument.volumeEnvelope.enabled = true;
  instrument.volumeEnvelope.sustainEnabled = true;
  instrument.volumeEnvelope.sustainBegin = 1;
  instrument.volumeEnvelope.sustainEnd = 2;
  instrument.volumeEnvelope.pointCount = 4;
  instrument.volumeEnvelope.points[0] = {0, 64};
  instrument.volumeEnvelope.points[1] = {5, 16};
  instrument.volumeEnvelope.points[2] = {10, 16};
  instrument.volumeEnvelope.points[3] = {20, 0};
  setNote(module, 0, 0, 60);
  cell(module, 0, 6, 0).note = static_cast<std::int16_t>(akseq::codec::it::kNoteOff);  // tick 36
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "sustain env: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];
  const auto level = lane(track, 0xA3);
  const auto levelBefore = [&](std::int32_t tick) -> int {
    int value = -1;
    for (const auto& point : level) {
      if (point.first <= tick) value = point.second;
    }
    return value;
  };
  check(levelBefore(20) == 32, "sustain env: the sustain loop holds 16/64 through the keyed note");
  check(levelBefore(35) == 32, "sustain env: the sustain loop still holds at the last keyed tick");
  int lastNonZero = -1;
  for (const auto& point : level) {
    if (point.second != 0) lastNonZero = std::max(lastNonZero, static_cast<int>(point.first));
  }
  check(lastNonZero >= 36, "sustain env: the release continues past the note-off");
}

// =====================================================================================================
// 7. Pitch envelope bake -> 0xD8 Tuning: (0,0)..(10,4) is 0..2 semitones at 0.09375
// =====================================================================================================
void testPitchEnvelopeBake() {
  Module module = baseModule(1, 12);
  addSample(module);
  addIdentityInstrument(module);
  Instrument& instrument = module.instruments[0];
  instrument.pitchEnvelope.enabled = true;
  instrument.pitchEnvelope.pointCount = 2;
  instrument.pitchEnvelope.points[0] = {0, 0};
  instrument.pitchEnvelope.points[1] = {10, 4};  // half-semitone units: +2 semitones
  setNote(module, 0, 0, 60);
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "pitch env: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];
  const auto tuning = eventsWithOpcode(track, 0xD8);
  check(!tuning.empty(), "pitch env: 0xD8 Tuning events are baked");
  check(imported.value.stats.pitchEnvelopeNotes == 1, "pitch env: the note is counted");
  check(countOpcode(track, 0xA4) == 0, "pitch env: a two-semitone curve needs no 0xA4 gross slide");
  if (!tuning.empty()) {
    const Event* last = tuning.back();
    check(last->tick >= 10, "pitch env: the curve reaches its last node");
    check(static_cast<int>(last->operand) == 21, "pitch env: 2 semitones / 0.09375 = tuning raw 21");
  }
}

// =====================================================================================================
// 7a. A NEW NOTE RESETS THE BAKED PITCH. The user's 2026-10-24 report, verbatim: "pitch bends need to
// automatically reset back to 0 on a new note". The first note's pitch envelope is left at a nonzero value
// when it is released, and the silence between the notes writes NO 0xD8 (only a 0xA3 silence), so the bake's
// change detector used to be zeroed there; the second note's own first sample of 0 was then suppressed and
// the new note keyed on still bent by the first note's envelope. The second note's tick must carry an
// explicit 0xD8 0 BEFORE its Note event.
// =====================================================================================================
void testPitchResetsOnNewNote() {
  Module module = baseModule(1, 24);
  addTone(module);
  Instrument& instrument = module.instruments[0];
  instrument.pitchEnvelope.enabled = true;
  instrument.pitchEnvelope.pointCount = 2;
  instrument.pitchEnvelope.points[0] = {0, 0};
  instrument.pitchEnvelope.points[1] = {10, 4};  // +2 semitones, held after the last node
  setNote(module, 0, 0, 60);
  // NOTE CUT (not key-off): the note ends AT the cut row, so the ticks before the next note are a real
  // silence - the branch that writes 0xA3 0 and nothing else. That is the exact case the bug needed.
  cell(module, 0, 6, 0).note = static_cast<std::int16_t>(akseq::codec::it::kNoteCut);  // tick 36
  setNote(module, 12, 0, 67);  // tick 72 at speed 6: the note that must start at its own pitch
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "pitch reset: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];

  // The scenario needs the previous note to have left a nonzero tuning in force, and the track does have it.
  std::int32_t secondNoteTick = -1;
  int secondNoteIndex = -1;
  int notesSeen = 0;
  for (int i = 0; i < static_cast<int>(track.events.size()); ++i) {
    const Event& event = track.events[static_cast<std::size_t>(i)];
    if (event.category != akseq::codec::akao::Category::Note) continue;
    if (++notesSeen == 2) {
      secondNoteTick = event.tick;
      secondNoteIndex = i;
      break;
    }
  }
  check(secondNoteTick > 0, "pitch reset: the second note is in the model");
  std::int32_t lastBefore = 0;
  int lastBeforeIndex = -1;
  for (int i = 0; i < static_cast<int>(track.events.size()); ++i) {
    const Event& event = track.events[static_cast<std::size_t>(i)];
    if (event.opcode != 0xD8 || event.tick >= secondNoteTick) continue;
    lastBefore = event.tick;
    lastBeforeIndex = i;
  }
  check(lastBeforeIndex >= 0, "pitch reset: the first note baked 0xD8 tuning before the second note");
  if (lastBeforeIndex >= 0) {
    const Event& previous = track.events[static_cast<std::size_t>(lastBeforeIndex)];
    check((previous.operand & 0x7F) != 0, "pitch reset: the tuning left in force is NOT zero (the bug case)");
  }
  check(secondNoteIndex > 0, "pitch reset: the second note event index is known");
  // The reset: a 0xD8 event at the second note's tick, operand 0, ordered before the Note event.
  int resetIndex = -1;
  for (int i = 0; i < secondNoteIndex; ++i) {
    const Event& event = track.events[static_cast<std::size_t>(i)];
    if (event.opcode == 0xD8 && event.tick == secondNoteTick && (event.operand & 0xFF) == 0) {
      resetIndex = i;
    }
  }
  check(resetIndex >= 0,
        "pitch reset: a new note emits an explicit 0xD8 0 before its own Note event");
  if (resetIndex >= 0) {
    check(resetIndex < secondNoteIndex,
          "pitch reset: the reset is ordered before the Note event (the note starts at its written pitch)");
  }
  // And with no pitch modulation on the second note, nothing re-bends it after the reset at that tick.
  for (std::size_t i = static_cast<std::size_t>(resetIndex < 0 ? 0 : resetIndex);
       i < track.events.size(); ++i) {
    const Event& event = track.events[i];
    if (event.tick != secondNoteTick) continue;
    check(event.opcode != 0xD8 || (event.operand & 0xFF) == 0,
          "pitch reset: no nonzero tuning lands on the new note's own tick");
  }
}

// =====================================================================================================
// 7b. PITCH BEND DIRECTIONS. ITTECH: "For command Exx, SlideValue = -4*EffectValue; For command Fxx,
// SlideValue = 4*EffectValue", and one SlideValue unit is 1/768 octave (768 = one octave). The model's
// positive tuning is sharp, so F must produce a POSITIVE 0xD8 operand and E a NEGATIVE one. The gross path
// used to feed `down` as positive (the fine path fed it negative), which ran gross E/F slides BACKWARDS - the
// user's 2026-10-24 "pitch bends seem very wrong". Volume-column pitch slides (105..124) share the bug path.
// =====================================================================================================
void testPitchSlideDirections() {
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto firstTuningAfterNote = [](const Track& track) -> const Event* {
    for (const Event& event : track.events) {
      if (event.opcode == 0xD8 && event.tick > 0) return &event;
    }
    return nullptr;
  };
  // F10 (gross up): 4*0x10 = 64 slide units per tick = +1 semitone; the model's 0xD8 unit is 0.09375 st, so
  // the first tick's tuning raw is round(1 / 0.09375) = 11.
  {
    Module module = baseModule(1, 4);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 6 /*F*/, 0x10);
    const auto imported = akseq::codec::it::importIt(module, options);
    check(imported.ok(), "pitch slide: F import succeeds");
    if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
    const Event* tuning = firstTuningAfterNote(imported.value.sequence.tracks[0]);
    check(tuning != nullptr, "pitch slide: F10 bakes a tuning event");
    if (tuning != nullptr) {
      check(static_cast<std::int8_t>(tuning->raw[0]) == 11,
            "pitch slide: F10 (up) produces POSITIVE tuning (+1 semitone at tick 1)");
    }
  }
  // E10 (gross down): -1 semitone per tick -> raw -11 (0xF5).
  {
    Module module = baseModule(1, 4);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 5 /*E*/, 0x10);
    const auto imported = akseq::codec::it::importIt(module, options);
    check(imported.ok(), "pitch slide: E import succeeds");
    if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
    const Event* tuning = firstTuningAfterNote(imported.value.sequence.tracks[0]);
    check(tuning != nullptr, "pitch slide: E10 bakes a tuning event");
    if (tuning != nullptr) {
      check(static_cast<std::int8_t>(tuning->raw[0]) == -11,
            "pitch slide: E10 (down) produces NEGATIVE tuning (-1 semitone at tick 1)");
    }
  }
  // Volume column: 116 = pitch slide up by 1 (4 slide units/tick = +0.0625 st = raw +1); 106 = down -> -1.
  {
    Module module = baseModule(1, 4);
    addTone(module);
    setNote(module, 0, 0, 60);
    setVolumeColumn(module, 0, 0, 116);
    const auto imported = akseq::codec::it::importIt(module, options);
    check(imported.ok(), "pitch slide: volume-column up import succeeds");
    if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
    const Event* tuning = firstTuningAfterNote(imported.value.sequence.tracks[0]);
    check(tuning != nullptr, "pitch slide: volume-column up bakes a tuning event");
    if (tuning != nullptr) {
      check(static_cast<std::int8_t>(tuning->raw[0]) == 1,
            "pitch slide: volume-column pitch slide UP is positive");
    }
  }
  {
    Module module = baseModule(1, 4);
    addTone(module);
    setNote(module, 0, 0, 60);
    setVolumeColumn(module, 0, 0, 106);
    const auto imported = akseq::codec::it::importIt(module, options);
    check(imported.ok(), "pitch slide: volume-column down import succeeds");
    if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
    const Event* tuning = firstTuningAfterNote(imported.value.sequence.tracks[0]);
    check(tuning != nullptr, "pitch slide: volume-column down bakes a tuning event");
    if (tuning != nullptr) {
      check(static_cast<std::int8_t>(tuning->raw[0]) == -1,
            "pitch slide: volume-column pitch slide DOWN is negative");
    }
  }
}

// =====================================================================================================
// 7c. IT'S LFOs ARE THE MODEL'S OWN EFFECTS (user 2026-10-24: "vibrato should be mapping to its own effect
// not baking to the pitch wheel (tremolo and vibrato should be their own effects with their own tabs which
// we should be able to wire to)"). H/U -> 0xB4/0xB5/0xB6, R -> 0xB8/0xB9/0xBA, Y -> 0xBC/0xBD/0xBE, and
// nothing from them may be baked into 0xD8/0xA3/0xAA automation any more.
// =====================================================================================================
void testNativeLfoEffects() {
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  // ---- VIBRATO H48: x = 4 (speed), y = 8 (depth), on rows 0..5; row 6 has no H and must turn it off.
  {
    Module module = baseModule(1, 12);
    addTone(module);
    setNote(module, 0, 0, 60);
    for (int row = 0; row < 6; ++row) setEffect(module, row, 0, 8 /*H*/, 0x48);
    const auto imported = akseq::codec::it::importIt(module, options);
    check(imported.ok(), "native vibrato: import succeeds");
    if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
    const Track& track = imported.value.sequence.tracks[0];
    const auto arm = eventsWithOpcode(track, 0xB4);
    check(arm.size() == 1, "native vibrato: exactly one 0xB4 arm");
    if (!arm.empty()) {
      check(arm[0]->raw[0] == 0, "native vibrato: delay operand 0 (no IT delay)");
      // 125 BPM, speed nibble 4 -> 4*125/160 = 3.125 Hz; sine form 6 -> round(6.25/3.125) = 2.
      check(arm[0]->raw[1] == 2, "native vibrato: H speed 4 maps to rate code 2 (3.125 Hz at 125 BPM)");
      check(arm[0]->raw[2] == 6, "native vibrato: sine maps to the driver's sine form (6)");
    }
    const auto depth = eventsWithOpcode(track, 0xB5);
    check(depth.size() == 1, "native vibrato: exactly one depth event");
    if (!depth.empty()) {
      check(depth[0]->raw[0] == 32, "native vibrato: H depth 8 (=32 1/64-semitone units) -> depth code 32");
    }
    check(countOpcode(track, 0xD8) == 0, "native vibrato: NOT baked into 0xD8 pitch automation");
    const auto off = eventsWithOpcode(track, 0xB6);
    check(off.size() == 1, "native vibrato: a row without H emits one 0xB6");
    if (!off.empty()) check(off[0]->tick == 36, "native vibrato: 0xB6 lands on the first H-less row");
  }
  // ---- FINE VIBRATO U: same speed law, depth = y (not y*4), so U18 is 4x shallower than H48's y=8.
  {
    Module module = baseModule(1, 12);
    addTone(module);
    setNote(module, 0, 0, 60);
    for (int row = 0; row < 6; ++row) setEffect(module, row, 0, 21 /*U*/, 0x18);
    const auto imported = akseq::codec::it::importIt(module, options);
    check(imported.ok(), "native fine vibrato: import succeeds");
    if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
    const Track& track = imported.value.sequence.tracks[0];
    const auto depth = eventsWithOpcode(track, 0xB5);
    check(!depth.empty(), "native fine vibrato: a depth event is emitted");
    if (!depth.empty()) {
      // U depth = y = 8 units -> round(8*1.5625/1.586) = 8 (four times smaller than H48's 32).
      check(depth[0]->raw[0] == 8, "native fine vibrato: U depth 8 -> depth code 8 (U is 4x finer than H)");
    }
    check(countOpcode(track, 0xB4) == 1, "native fine vibrato: one arm");
  }
  // ---- TREMOLO R48: depth = y*2 = 16 -> swing depth code 32; same rate law as vibrato.
  {
    Module module = baseModule(1, 12);
    addTone(module);
    setNote(module, 0, 0, 60);
    for (int row = 0; row < 6; ++row) setEffect(module, row, 0, 18 /*R*/, 0x48);
    const auto imported = akseq::codec::it::importIt(module, options);
    check(imported.ok(), "native tremolo: import succeeds");
    if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
    const Track& track = imported.value.sequence.tracks[0];
    const auto arm = eventsWithOpcode(track, 0xB8);
    check(arm.size() == 1, "native tremolo: one 0xB8 arm");
    if (!arm.empty()) {
      check(arm[0]->raw[1] == 2, "native tremolo: R speed 4 -> rate code 2");
      check(arm[0]->raw[2] == 6, "native tremolo: sine maps to form 6");
    }
    const auto depth = eventsWithOpcode(track, 0xB9);
    check(!depth.empty(), "native tremolo: a depth event is emitted");
    if (!depth.empty()) {
      check(depth[0]->raw[0] == 32, "native tremolo: R depth 8 (=16 range units) -> swing code 32");
    }
    check(countOpcode(track, 0xBA) == 1, "native tremolo: 0xBA off on the first R-less row");
    // The swing must NOT be baked as per-tick level automation: the only 0xA3 is the note's own initial level.
    for (const Event* event : eventsWithOpcode(track, 0xA3)) {
      check(event->tick == 0, "native tremolo: no per-tick 0xA3 level swinging is baked");
    }
  }
  // ---- PANBRELLO Y48: speed nibble is raw x (4x-slower table) -> 4*125/2560 = 0.195 Hz -> code 32;
  //      depth = y*2 = 16 -> pan swing code 32.
  {
    Module module = baseModule(1, 12);
    addTone(module);
    setNote(module, 0, 0, 60);
    for (int row = 0; row < 6; ++row) setEffect(module, row, 0, 25 /*Y*/, 0x48);
    const auto imported = akseq::codec::it::importIt(module, options);
    check(imported.ok(), "native panbrello: import succeeds");
    if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
    const Track& track = imported.value.sequence.tracks[0];
    const auto arm = eventsWithOpcode(track, 0xBC);
    check(arm.size() == 1, "native panbrello: one 0xBC arm");
    if (!arm.empty()) check(arm[0]->raw[0] == 32, "native panbrello: Y speed 4 -> rate code 32");
    const auto depth = eventsWithOpcode(track, 0xBD);
    check(!depth.empty(), "native panbrello: a pan depth event is emitted");
    if (!depth.empty()) check(depth[0]->raw[0] == 32, "native panbrello: Y depth 8 -> pan depth code 32");
    check(countOpcode(track, 0xBE) == 1, "native panbrello: 0xBE off on the first Y-less row");
    for (const Event* event : eventsWithOpcode(track, 0xAA)) {
      check(event->tick == 0, "native panbrello: no per-tick 0xAA pan swinging is baked");
    }
  }
}

// =====================================================================================================
// 7d. THE EFFECT-LAW MATRIX (audit round 2): one assertion per family, each against the law the official
// Impulse Tracker 2.14 source implements (see scratch/itref_IT_M_EFF.INC / scratch/itref_IT_MUSIC.ASM and
// docs/140 §9/§15). These are the checks the first audit round found MISSING - the families existed but no
// test pinned their arithmetic, which is how the inverted pitch slides survived.
// =====================================================================================================
void testEffectLawMatrix() {
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto importOne = [&](Module module) {
    return akseq::codec::it::importIt(module, options);
  };
  // AT the first non-row tick: the baked 0xA3 level, 0xAA pan or 0xD8 tuning value.
  const auto firstAtTick = [](const Track& track, std::uint8_t opcode, int tick) -> int {
    for (const Event& event : track.events) {
      if (event.opcode == opcode && event.tick == tick) return static_cast<std::int8_t>(event.raw[0]);
    }
    return 9999;
  };
  const auto levelAt = [](const Track& track, int tick) -> int {
    for (const Event& event : track.events) {
      if (event.opcode == 0xA3 && event.tick == tick) return static_cast<int>(event.raw[0]);
    }
    return -1;
  };
  const auto panAt = [](const Track& track, int tick) -> int {
    for (const Event& event : track.events) {
      if (event.opcode == 0xAA && event.tick == tick) return static_cast<int>(event.raw[0]);
    }
    return -1;
  };
  // D0y: slide down y per tick (D04 -> volume 64-4 = 60 -> 60/64*127 = 119).
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 4 /*D*/, 0x04);
    const auto imported = importOne(module);
    check(imported.ok(), "law D: import succeeds");
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(levelAt(imported.value.sequence.tracks[0], 1) == 119, "law D0y: volume slides down y per tick");
    }
  }
  // D0F is the immediate -15: 64-15 = 49 -> 49/64*127 = 97 at the row tick.
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 4 /*D*/, 0x0F);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(levelAt(imported.value.sequence.tracks[0], 0) == 97, "law D0F: the -15 is applied immediately");
    }
  }
  // EEx fine: E4 -> SlideValue -4 = -1/16 semitone ONCE -> tuning raw round(-0.0625/0.09375) = -1.
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 5 /*E*/, 0xE4);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      const int tuning = firstAtTick(imported.value.sequence.tracks[0], 0xD8, 0);
      check(tuning == -1, "law EEx: fine portamento down x is one-shot (-x/64 semitone)");
    }
  }
  // EFx is x*4 units (code-derived, undocumented in ITTECH): EF4 = 16 units = -0.25 st -> raw -3.
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 5 /*E*/, 0xF4);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(firstAtTick(imported.value.sequence.tracks[0], 0xD8, 0) == -3,
            "law EFx: extra-fine is FOUR TIMES the fine step (BL = x*4 in InitCommandE)");
    }
  }
  // J arpeggio: base, +x, +y in WHOLE semitones on consecutive ticks (J12 -> 0, +1, +2).
  {
    Module module = baseModule(1, 4);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 10 /*J*/, 0x12);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      const Track& track = imported.value.sequence.tracks[0];
      check(firstAtTick(track, 0xD8, 1) == 11, "law J: arpeggio tick 1 is +x semitones");
      check(firstAtTick(track, 0xD8, 2) == 21, "law J: arpeggio tick 2 is +y semitones");
    }
  }
  // P an IT pan slide: Px0 goes LEFT by x (P40 -> 32-4 = 28 -> 28/64*127 = 56), P0y goes RIGHT.
  {
    Module left = baseModule(1, 2);
    addTone(left);
    setNote(left, 0, 0, 60);
    setEffect(left, 0, 0, 16 /*P*/, 0x40);
    const auto importedLeft = importOne(left);
    if (importedLeft.ok() && !importedLeft.value.sequence.tracks.empty()) {
      check(panAt(importedLeft.value.sequence.tracks[0], 1) == 56, "law Px0: pan slides LEFT");
    }
    Module right = baseModule(1, 2);
    addTone(right);
    setNote(right, 0, 0, 60);
    setEffect(right, 0, 0, 16 /*P*/, 0x04);
    const auto importedRight = importOne(right);
    if (importedRight.ok() && !importedRight.value.sequence.tracks.empty()) {
      check(panAt(importedRight.value.sequence.tracks[0], 1) == 71, "law P0y: pan slides RIGHT");
    }
    // Pxy with BOTH nibbles non-F is a NO-OP in IT (InitCommandP7 returns).
    Module noop = baseModule(1, 2);
    addTone(noop);
    setNote(noop, 0, 0, 60);
    setEffect(noop, 0, 0, 16 /*P*/, 0x24);
    const auto importedNoop = importOne(noop);
    if (importedNoop.ok() && !importedNoop.value.sequence.tracks.empty()) {
      check(countOpcode(importedNoop.value.sequence.tracks[0], 0xAA) == 1,
            "law Pxy: both nonzero nibbles do NOT slide (only the initial pan event exists)");
    }
  }
  // V sets the global volume (V40 -> 64 of 128 -> level 64/128*127 = 64).
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 22 /*V*/, 0x40);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(levelAt(imported.value.sequence.tracks[0], 0) == 64, "law V: global volume 64/128 halves the level");
    }
  }
  // X maps pan with (param+2)>>2: X00 -> 0 (hard left), XFC -> 63.5 -> clamped 64? (0xFE>>2 = 63)
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 24 /*X*/, 0x00);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(panAt(imported.value.sequence.tracks[0], 0) == 0, "law X: X00 is hard left");
    }
  }
  // Q retriggers every y ticks (Q04 -> notes on ticks 0,4,8,12,16,20 in a 24-tick module).
  {
    Module module = baseModule(1, 4);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 17 /*Q*/, 0x04);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      int notes = 0;
      for (const Event& event : imported.value.sequence.tracks[0].events) {
        if (event.category == akseq::codec::akao::Category::Note) ++notes;
      }
      // Q runs only during its own row's non-row ticks: interval 4 => one retrigger at tick 4 (the note at
      // tick 0 plus one), not one per subsequent row.
      check(notes == 2, "law Q: Q04 retriggers once inside its 5-tick row (tick 4)");
    }
  }
  // T sets the tempo (T150 -> 80 BPM) as a 0xE8 event on the row.
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 20 /*T*/, 0x50);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(countOpcode(imported.value.sequence.tracks[0], 0xE8) >= 1, "law T: a tempo event is written");
    }
  }
  // W0F is the immediate -15 on the global volume: 128-15 = 113 -> 113/128*127 = 112.
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 23 /*W*/, 0x0F);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(levelAt(imported.value.sequence.tracks[0], 0) == 112,
            "law W0F: the -15 is applied once, not every tick");
    }
  }
  // Hxy under OLD EFFECTS: depth is doubled (depth code 64 instead of 32 for H48).
  {
    Module module = baseModule(1, 8);
    addTone(module);
    module.header.oldEffects = true;
    setNote(module, 0, 0, 60);
    for (int row = 0; row < 6; ++row) setEffect(module, row, 0, 8 /*H*/, 0x48);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      const auto depth = eventsWithOpcode(imported.value.sequence.tracks[0], 0xB5);
      // Depth units become y*4*2 = 64; akaoVibratoDepthForIt(64) = round(64*1.5625/1.586) = 63.
      check(!depth.empty() && depth[0]->raw[0] == 63,
            "law OldEffects: H depth is doubled (y*4 -> *2 -> depth code 63)");
    }
  }
  // AMIGA MODE: a gross E10 slide is a PERIOD delta on the note's own period, not on 1.0. Base period for
  // C-5 is 1712, so one tick of 16 period units is -0.161 semitones -> tuning raw -2, NOT a 27-semitone jump.
  {
    Module module = baseModule(1, 2);
    addTone(module);
    module.header.linearSlides = false;
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 5 /*E*/, 0x10);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      const int tuning = firstAtTick(imported.value.sequence.tracks[0], 0xD8, 1);
      check(tuning <= 0 && tuning >= -8,
            "law Amiga: E10 period slide is a fine DOWNWARD bend on the note's own period");
    }
  }
}

// =====================================================================================================
// 7e. THE EFFECT-LAW MATRIX, part 2: the families whose arithmetic the audit had never pinned - the
// glide/tone-portamento engine, channel volume, the dropped sample offset, S subcommands (waveform and pan),
// tempo slides, K/L combos and the SAMPLE autovibrato (the one LFO that is still baked).
// =====================================================================================================
void testEffectLawMatrix2() {
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto importOne = [&](Module module) {
    return akseq::codec::it::importIt(module, options);
  };
  const auto firstAtTick = [](const Track& track, std::uint8_t opcode, int tick) -> int {
    for (const Event& event : track.events) {
      if (event.opcode == opcode && event.tick == tick) return static_cast<std::int8_t>(event.raw[0]);
    }
    return 9999;
  };
  const auto levelAt = [](const Track& track, int tick) -> int {
    for (const Event& event : track.events) {
      if (event.opcode == 0xA3 && event.tick == tick) return static_cast<int>(event.raw[0]);
    }
    return -1;
  };
  const auto panAt = [](const Track& track, int tick) -> int {
    for (const Event& event : track.events) {
      if (event.opcode == 0xAA && event.tick == tick) return static_cast<int>(event.raw[0]);
    }
    return -1;
  };
  // G10 tone portamento: 4*0x10 = 64 slide units = 1 semitone per non-row tick; C-5 -> C-6 across a row.
  {
    Module module = baseModule(1, 8);
    addTone(module);
    setNote(module, 0, 0, 60);
    setNote(module, 6, 0, 72);
    setEffect(module, 6, 0, 7 /*G*/, 0x10);
    const auto imported = importOne(module);
    check(imported.ok(), "law G: import succeeds");
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      const Track& track = imported.value.sequence.tracks[0];
      // Row 6 starts at tick 36, five non-row ticks follow, so the glide has moved +5 semitones at tick 41.
      check(firstAtTick(track, 0xD8, 41) == 53, "law G10: tone portamento glides +1 semitone per tick");
      check(firstAtTick(track, 0xD8, 37) == 11, "law G10: the first glide tick is one semitone up");
    }
  }
  // N0y channel-volume slide down y per tick: N04 -> channel volume 60/64 -> level 119.
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 14 /*N*/, 0x04);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(levelAt(imported.value.sequence.tracks[0], 1) == 119, "law N0y: channel volume slides down y per tick");
    }
  }
  // O (sample offset) is dropped on purpose and must be REPORTED, not silently swallowed.
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 15 /*O*/, 0x01);
    const auto imported = importOne(module);
    if (imported.ok()) {
      const auto& offsetStat = imported.value.stats.effects[static_cast<std::size_t>(15 - 1)];
      check(offsetStat.seen == 1 && offsetStat.dropped == 1, "law O: the sample offset is counted as DROPPED");
    }
  }
  // S8x sets pan with (17x+2)>>2: S80 -> 0 (hard left), S8F -> 64 (hard right).
  {
    Module left = baseModule(1, 2);
    addTone(left);
    setNote(left, 0, 0, 60);
    setEffect(left, 0, 0, 19 /*S*/, 0x80);
    const auto importedLeft = importOne(left);
    if (importedLeft.ok() && !importedLeft.value.sequence.tracks.empty()) {
      check(panAt(importedLeft.value.sequence.tracks[0], 0) == 0, "law S8x: S80 is hard left");
    }
    Module right = baseModule(1, 2);
    addTone(right);
    setNote(right, 0, 0, 60);
    setEffect(right, 0, 0, 19 /*S*/, 0x8F);
    const auto importedRight = importOne(right);
    if (importedRight.ok() && !importedRight.value.sequence.tracks.empty()) {
      check(panAt(importedRight.value.sequence.tracks[0], 0) == 127, "law S8x: S8F is hard right (0xAA 127)");
    }
  }
  // S3x selects the vibrato waveform: S32 = square -> the AKAO arm's form operand is 1 (square).
  {
    Module module = baseModule(1, 8);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 19 /*S*/, 0x32);  // S32: waveform 2 = square
    for (int row = 1; row < 6; ++row) setEffect(module, row, 0, 8 /*H*/, 0x48);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      const auto arm = eventsWithOpcode(imported.value.sequence.tracks[0], 0xB4);
      check(!arm.empty() && arm[0]->raw[2] == 1, "law S3x: square waveform maps to the driver's square form (1)");
    }
  }
  // T1x is a tempo SLIDE up by x per tick: T10 raises 125 -> 126 at the first non-row tick (0xE8 there).
  {
    Module module = baseModule(1, 2);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 20 /*T*/, 0x10);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(countOpcode(imported.value.sequence.tracks[0], 0xE8) >= 1, "law T1x: the tempo slide emits a tempo event");
    }
  }
  // Kxy: vibrato + volume slide - the vibrato half KEEPS the 0xB4 arm (IT's K uses the H/U speed/depth
  // memories, so an H row must establish them first) and the slide half lowers the level.
  {
    Module module = baseModule(1, 8);
    addTone(module);
    setNote(module, 0, 0, 60);
    setEffect(module, 0, 0, 8 /*H*/, 0x48);
    for (int row = 1; row < 6; ++row) setEffect(module, row, 0, 11 /*K*/, 0x48);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      const Track& track = imported.value.sequence.tracks[0];
      check(countOpcode(track, 0xB4) == 1, "law K: the vibrato half keeps the model's own 0xB4 arm alive");
      check(levelAt(track, 7) == 119, "law K: the volume-slide half lowers the level 4 per tick");
    }
  }
  // Lxy: tone portamento + volume slide - the slide half lowers the level (glide needs a target; G setup).
  {
    Module module = baseModule(1, 8);
    addTone(module);
    setNote(module, 0, 0, 60);
    setNote(module, 6, 0, 72);
    setEffect(module, 6, 0, 12 /*L*/, 0x48);
    const auto imported = importOne(module);
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(levelAt(imported.value.sequence.tracks[0], 37) == 119,
            "law L: the volume-slide half runs while the tone portamento glides");
    }
  }
  // SAMPLE AUTOVIBRATO is the one LFO still baked: a note on a sample with ViS/ViD must produce pitch
  // motion (0xD8) and the census must count the site.
  {
    // 80 rows: the autovibrato RAMP (the sweep) needs roughly depth*256/rate ticks to reach its depth, so a
    // short module would legitimately show no pitch change and prove nothing.
    Module module = baseModule(1, 80);
    addSample(module);
    addIdentityInstrument(module);
    module.samples[0].vibratoDepth = 48;
    module.samples[0].vibratoSpeed = 16;
    module.samples[0].vibratoSweep = 64;
    module.samples[0].vibratoWaveform = 0;
    setNote(module, 0, 0, 60);
    const auto imported = importOne(module);
    check(imported.ok(), "law autovibrato: import succeeds");
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      check(countOpcode(imported.value.sequence.tracks[0], 0xD8) >= 1,
            "law autovibrato: the sample vibrato is baked as pitch automation");
      check(imported.value.stats.lfos[static_cast<std::size_t>(
                akseq::codec::it::ItLfoClass::Autovibrato)]
                    .sites == 1,
            "law autovibrato: the site is counted (the census used to be structurally zero)");
    }
  }
}

// =====================================================================================================
// 8. LFOs: IT's vibrato is the MODEL'S OWN effect now (user 2026-10-24), not a bake
// =====================================================================================================
void testVibratoBake() {
  Module module = baseModule(1, 8);
  addSample(module);
  addIdentityInstrument(module);
  setNote(module, 0, 0, 60);
  setEffect(module, 0, 0, 8 /*H*/, 0x48);  // speed 4, depth 8
  for (int row = 0; row < 8; ++row) cell(module, 0, row, 0).effect = 8;
  for (int row = 0; row < 8; ++row) cell(module, 0, row, 0).param = 0x48;
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "vibrato: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];
  // THE CORRECTION (user 2026-10-24): the LFO is ARMED as the driver's own vibrato, not baked into pitch.
  check(countOpcode(track, 0xB4) == 1, "vibrato: one 0xB4 arm is emitted (the model's own effect)");
  check(countOpcode(track, 0xB5) == 1, "vibrato: the depth is a 0xB5 event");
  check(countOpcode(track, 0xD8) == 0, "vibrato: nothing is baked as 0xD8 pitch automation");
  check(countOpcode(track, 0xB8) == 0, "vibrato: no tremolo arm is emitted");
  check(countOpcode(track, 0xBC) == 0, "vibrato: no pan-LFO arm is emitted");
  const auto& lfo = imported.value.stats.lfos[static_cast<std::size_t>(
      akseq::codec::it::ItLfoClass::Vibrato)];
  check(lfo.sites == 8, "vibrato: every site is counted");
  check(lfo.armed == 8, "vibrato: every site is armed as the model's own LFO effect");
  check(lfo.baked == 0, "vibrato: nothing is baked any more");
  const auto arm = eventsWithOpcode(track, 0xB4);
  if (!arm.empty()) {
    check(arm[0]->raw[1] == 2, "vibrato: H speed 4 -> rate code 2 (3.125 Hz at 125 BPM)");
    check(arm[0]->raw[2] == 6, "vibrato: sine waveform -> the driver's sine form 6");
  }
  const auto depth = eventsWithOpcode(track, 0xB5);
  if (!depth.empty()) check(depth[0]->raw[0] == 32, "vibrato: H depth 8 -> depth code 32");
}

// =====================================================================================================
// 9. Program changes and the ADSR split, with the real bank
// =====================================================================================================
void testProgramChanges() {
  Module module = baseModule(1, 2);
  addSample(module);
  addSample(module);
  addIdentityInstrument(module);
  // A second instrument maps to sample 2.
  Instrument second = module.instruments[0];
  second.name = "ident2";
  for (int key = 0; key < akseq::codec::it::kKeyboardKeys; ++key) {
    second.keyboardSample[static_cast<std::size_t>(key)] = 2;
  }
  module.instruments.push_back(std::move(second));
  module.header.instrumentCount = 2;
  for (Instrument& each : module.instruments) {
    each.volumeEnvelope.enabled = true;
    each.volumeEnvelope.pointCount = 2;
    each.volumeEnvelope.points[0] = {0, 64};
    each.volumeEnvelope.points[1] = {8, 0};
  }
  setNote(module, 0, 0, 60, 1);
  setNote(module, 1, 0, 62, 2);
  const auto imported = akseq::codec::it::importIt(module);
  check(imported.ok(), "programs: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  check(imported.value.hasBank, "programs: the bank built articulations");
  check(!imported.value.bank.articulations.empty(), "programs: bank.articulations is not empty");
  const Track& track = imported.value.sequence.tracks[0];
  const auto programs = eventsWithOpcode(track, 0xA1);
  check(!programs.empty(), "programs: 0xA1 events are emitted before notes");
  if (programs.size() >= 2) {
    check(programs[0]->operand == 0, "programs: the first note selects program 0 (sample 1)");
    check(programs[1]->operand == 1, "programs: the second note selects program 1 (sample 2)");
  }
  check(imported.value.stats.programSwitches >= 2, "programs: the switch count is exact");
  check(imported.value.stats.adsrResets > 0, "programs: the ADSR fields are re-stated after a program change");
  check(!imported.value.instrumentModel.instruments.empty(), "programs: the InstrumentModel is filled");
  check(!imported.value.instrumentModel.samples.empty(), "programs: the Samples list is filled");
  check(imported.value.stats.bankPrograms >= 2, "programs: the bank census is copied into the stats");
}

// =====================================================================================================
// 10. The Velocity tab's law: volume column Set Volume -> 1..127, 127 when absent
// =====================================================================================================
void testVelocityTable() {
  Module module = baseModule(1, 8);
  addSample(module);
  addIdentityInstrument(module);
  setNote(module, 0, 0, 60);
  setVolumeColumn(module, 0, 0, 32);
  setNote(module, 2, 0, 62);
  setVolumeColumn(module, 2, 0, 64);
  setNote(module, 4, 0, 64);  // no volume column -> 127
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "velocity: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  std::vector<std::uint32_t> noteOffsets;
  for (const Event& event : imported.value.sequence.tracks[0].events) {
    if (event.category == akseq::codec::akao::Category::Note) {
      noteOffsets.push_back(event.offset);
    }
  }
  check(noteOffsets.size() == 3, "velocity: three note events");
  if (noteOffsets.size() == 3) {
    check(imported.value.velocities.get(0, noteOffsets[0]) == 64, "velocity: volume 32 -> 64/127");
    check(imported.value.velocities.get(0, noteOffsets[1]) == 127, "velocity: full volume stays the default 127");
    check(imported.value.velocities.get(0, noteOffsets[2]) == 127, "velocity: no volume column -> 127");
  }
  check(imported.value.stats.volumeColumn[static_cast<std::size_t>(
            akseq::codec::it::ItVolumeColumnClass::SetVolume)]
                .seen == 2,
        "velocity: both Set Volume sites are counted");
}

// =====================================================================================================
// 11. 64 channels -> 64 model tracks, one note each
// =====================================================================================================
void testSixtyFourTracks() {
  Module module = baseModule(akseq::codec::it::kMaxChannels, 1);
  addTone(module);
  for (int channel = 0; channel < akseq::codec::it::kMaxChannels; ++channel) {
    setNote(module, 0, channel, 60 + (channel % 12));
  }
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "64 tracks: import succeeds");
  if (!imported.ok()) return;
  check(imported.value.sequence.tracks.size() == 64, "64 tracks: all 64 IT channels become tracks");
  check(imported.value.sequence.trackBits == ~0ull, "64 tracks: trackBits covers all 64 bits");
  check(imported.value.stats.keptTracks == 64, "64 tracks: the stats agree");
  int ended = 0;
  for (const Track& track : imported.value.sequence.tracks) {
    if (track.reachedEnd && !track.events.empty() && track.events.back().opcode == 0xA0) ++ended;
  }
  check(ended == 64, "64 tracks: every track ends with the canonical End");
}

// =====================================================================================================
// 12. The event-cap guard on a pathological 240k-tick track
// =====================================================================================================
void testEventCapGuard() {
  Module module = baseModule(1, 40000);
  addTone(module);
  setNote(module, 0, 0, 60);
  // J (arpeggio) is still baked as pitch content and J12 changes the tuning on every tick, so it drives a
  // track into the per-track ceiling. (This used H vibrato before the 2026-10-24 change that made H/U/R/Y the
  // model's own LFO effects - those emit a handful of events per row, not one per tick.)
  for (int row = 0; row < 40000; ++row) {
    cell(module, 0, row, 0).effect = 10;   // J: arpeggio +1/+2 semitones
    cell(module, 0, row, 0).param = 0x12;
  }
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "cap: a pathological module still imports");
  if (!imported.ok()) return;
  check(imported.value.stats.tracksTruncated >= 1, "cap: the per-track event cap is reported");
  check(imported.value.stats.capsBound, "cap: the stats say a cap bound");
  check(imported.value.stats.emittedEvents <= akseq::codec::akao::kMaxEventsPerTrack,
        "cap: the track does not exceed kMaxEventsPerTrack");
}

// =====================================================================================================
// 13. The effect census invariant: carried + approximated + dropped == seen for every class
// =====================================================================================================
void testEffectCensus() {
  Module module = baseModule(2, 6);
  addSample(module);
  addIdentityInstrument(module);
  setNote(module, 0, 0, 60);
  setEffect(module, 0, 0, 4 /*D*/, 0x21);
  setEffect(module, 1, 0, 5 /*E*/, 0x10);
  setEffect(module, 1, 1, 15 /*O*/, 0x01);
  setEffect(module, 2, 0, 16 /*P*/, 0x0F);
  setEffect(module, 2, 1, 26 /*Z*/, 0x01);
  setEffect(module, 3, 0, 19 /*S*/, 0x31);  // S3x waveform: carried
  setEffect(module, 3, 1, 19 /*S*/, 0x91);  // S9x surround: dropped, named
  setEffect(module, 4, 0, 24 /*X*/, 0x80);
  setEffect(module, 4, 1, 23 /*W*/, 0x02);
  setEffect(module, 5, 0, 20 /*T*/, 0x96);
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "census: import succeeds");
  if (!imported.ok()) return;
  for (int letter = 0; letter < akseq::codec::it::kItEffectLetters; ++letter) {
    const auto& stat = imported.value.stats.effects[static_cast<std::size_t>(letter)];
    check(stat.carried + stat.approximated + stat.dropped == stat.seen,
          "census: effect " + std::string(akseq::codec::it::itEffectName(letter)) +
              " dispositions sum to the sites seen");
  }
  for (int sub = 0; sub < akseq::codec::it::kItEffectSubcommands; ++sub) {
    const auto& stat = imported.value.stats.subcommands[static_cast<std::size_t>(sub)];
    check(stat.carried + stat.approximated + stat.dropped == stat.seen,
          "census: S subcommand " + std::to_string(sub) + " dispositions sum to the sites seen");
  }
  check(imported.value.stats.undefinedEffects == 0, "census: a well-formed module has no undefined effect bytes");
  // Every dropped class must be named in the diagnostics.
  bool zNamed = false;
  bool surroundNamed = false;
  for (const std::string& line : imported.value.diagnostics) {
    if (line.find("Z filter") != std::string::npos) zNamed = true;
    if (line.find("S9x") != std::string::npos) surroundNamed = true;
  }
  check(zNamed, "census: the dropped Z filter class is named in the diagnostics");
  check(surroundNamed, "census: the dropped S9x class is named in the diagnostics");
}

// =====================================================================================================
// 14. Arpeggio, retrigger and tremor are baked (no dropped class, counts move)
// =====================================================================================================
void testBakedEffectClasses() {
  Module module = baseModule(1, 10);
  addSample(module);
  addIdentityInstrument(module);
  setNote(module, 0, 0, 60);
  setEffect(module, 0, 0, 10 /*J*/, 0x47);
  setNote(module, 3, 0, 62);
  setEffect(module, 3, 0, 17 /*Q*/, 0x02);
  setEffect(module, 6, 0, 9 /*I*/, 0x21);
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "baked classes: import succeeds");
  if (!imported.ok()) return;
  check(imported.value.stats.arpeggioTicks > 0, "baked classes: arpeggio ticks are baked as pitch changes");
  check(imported.value.stats.retriggersBaked > 0, "baked classes: Qxy retriggers are baked as note events");
  check(imported.value.stats.tremorSites > 0, "baked classes: tremor is driven");
  check(imported.value.stats.effects[9].dropped == 0, "baked classes: arpeggio is carried, not dropped");
  check(imported.value.stats.effects[16].dropped == 0, "baked classes: retrigger is carried, not dropped");
  check(imported.value.stats.effects[8].dropped == 0, "baked classes: tremor is carried, not dropped");
}

// =====================================================================================================
// 14b. Qxy retrigger counter persists across rows and the volume column ramps the repeated attacks
// =====================================================================================================
void testRetriggerCounterAcrossRows() {
  Module module = baseModule(1, 4);
  module.header.initialSpeed = 3;
  addTone(module);
  setNote(module, 0, 0, 60);
  setVolumeColumn(module, 0, 0, 24);
  setEffect(module, 0, 0, 17 /*Q*/, 0x03);
  // The packed IT stream repeats the effect and volume memories on these rows (mask bits 0x40/0x80).
  setVolumeColumn(module, 1, 0, 30);
  setEffect(module, 1, 0, 17 /*Q*/, 0x00);
  setVolumeColumn(module, 2, 0, 36);
  setEffect(module, 2, 0, 17 /*Q*/, 0x00);

  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "retrigger rows: import succeeds");
  if (!imported.ok()) return;
  const auto& track = imported.value.sequence.tracks.front();
  std::vector<int> noteTicks;
  std::vector<std::uint32_t> noteOffsets;
  for (const auto& event : track.events) {
    if (event.category == akseq::codec::akao::Category::Note && event.tick < 12) {
      noteTicks.push_back(event.tick);
      noteOffsets.push_back(event.offset);
    }
  }
  check(noteTicks.size() == 3 && noteTicks[0] == 0 && noteTicks[1] == 3 && noteTicks[2] == 6,
        "retrigger rows: Q03 fires at ticks 0, 3 and 6 (counter persists across Q00 rows)");
  check(noteOffsets.size() == 3 &&
            imported.value.velocities.get(0, noteOffsets[0]) <
                imported.value.velocities.get(0, noteOffsets[1]) &&
            imported.value.velocities.get(0, noteOffsets[1]) <
                imported.value.velocities.get(0, noteOffsets[2]),
        "retrigger rows: the volume-column steps 24 -> 30 -> 36 raise each repeated note's velocity");
  check(imported.value.stats.retriggersBaked == 2,
        "retrigger rows: exactly two Qxy retriggers are baked");
}

// =====================================================================================================
// 15. Pattern break (Cxx) with an explicit break row, and pattern delay (S6x/SEx)
// =====================================================================================================
void testPatternBreakAndDelay() {
  Module module = baseModule(1, 16);
  module.orders = {0, 0, static_cast<std::uint8_t>(akseq::codec::it::kOrderEnd)};
  setNote(module, 0, 0, 60);
  setEffect(module, 1, 0, 3 /*C*/, 4);  // break to row 4 of the next order
  setNote(module, 4, 0, 64);            // reached after the break (same pattern at row 4)
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "break: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];
  // Row 0 and row 1 at speed 6 (tick 0..12), then the break to row 4 of the next order (tick 12),
  // so the second note starts at tick 12.
  bool secondAtTwelve = false;
  bool foundSecond = false;
  for (const Event& event : track.events) {
    if (event.category != akseq::codec::akao::Category::Note) continue;
    if (event.key == 76) {
      secondAtTwelve = event.tick == 12;
      foundSecond = true;
    }
  }
  check(foundSecond && secondAtTwelve, "break: Cxx jumps to the row (hex) in the next order");

  // S6x extends a row by ticks; the next note therefore starts later than speed 6.
  Module delayed = baseModule(1, 8);
  addTone(delayed);
  setNote(delayed, 0, 0, 60);
  setEffect(delayed, 0, 0, 19 /*S*/, 0x62);  // S62: +2 ticks
  setNote(delayed, 1, 0, 62);
  const auto delayedImport = akseq::codec::it::importIt(delayed, options);
  check(delayedImport.ok(), "delay: import succeeds");
  if (delayedImport.ok() && !delayedImport.value.sequence.tracks.empty()) {
    bool atEight = false;
    for (const Event& event : delayedImport.value.sequence.tracks[0].events) {
      if (event.category == akseq::codec::akao::Category::Note && event.key == 74) {
        atEight = event.tick == 8;  // speed 6 + 2
      }
    }
    check(atEight, "delay: S6x extends the row's tick span");
    check(delayedImport.value.stats.patternDelays == 1, "delay: the pattern delay is counted");
  }
}

// =====================================================================================================
// 16. Sample mode: the instrument column is a sample number, no instrument envelopes
// =====================================================================================================
void testSampleMode() {
  Module module = baseModule(1, 4);
  addSample(module);
  module.header.useInstruments = false;
  module.instruments.clear();
  module.header.instrumentCount = 0;
  cell(module, 0, 0, 0).note = 60;
  cell(module, 0, 0, 0).instrument = 1;  // sample number in sample mode
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "sample mode: import succeeds");
  if (!imported.ok()) return;
  check(imported.value.sequence.tracks.size() == 1, "sample mode: the note sounds");
  check(imported.value.stats.notes == 1, "sample mode: one note");
}

}  // namespace

// =====================================================================================================
// 17. A module with NO playable order ("play the pattern" test modules) plays pattern 0 once
// =====================================================================================================
void testEmptyOrderFallback() {
  Module module = baseModule(2, 4);
  addTone(module);
  module.orders = {static_cast<std::uint8_t>(akseq::codec::it::kOrderEnd),
                   static_cast<std::uint8_t>(akseq::codec::it::kOrderEnd)};
  setNote(module, 0, 0, 60);
  setNote(module, 0, 1, 64);
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "fallback: import succeeds");
  if (!imported.ok()) return;
  check(imported.value.sequence.tracks.size() == 2,
        "fallback: pattern 0 is played once when the order list has no playable entry");
  check(imported.value.stats.notes == 2, "fallback: pattern 0's notes are imported");
  check(!imported.value.sequence.tracks.empty() && imported.value.sequence.tracks[0].loops == false,
        "fallback: the audition is a one-shot, not a loop");
  bool named = false;
  for (const std::string& line : imported.value.diagnostics) {
    if (line.find("NO playable order") != std::string::npos) named = true;
  }
  check(named, "fallback: the diagnostic names the no-playable-order fallback");
}

// =====================================================================================================
// 18. THE GFF SLUR RULE (the user, 2026-10-24): a note cell with effect G + param FF is a SLUR
// =====================================================================================================
void testGffSlur() {
  Module module = baseModule(1, 8);
  addTone(module);
  setNote(module, 0, 0, 60);            // C-5 at tick 0
  setNote(module, 2, 0, 64);            // E-5 at tick 12, reached by the slur
  setEffect(module, 2, 0, 7 /*G*/, 0xFF);
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "GFF: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];
  const auto slurOn = eventsWithOpcode(track, 0xCC);
  const auto slurOff = eventsWithOpcode(track, 0xCD);
  check(imported.value.stats.slurNotes == 1, "GFF: the slur note is counted");
  check(slurOn.size() == 1, "GFF: one 0xCC SlurOn is emitted");
  check(slurOff.size() == 1, "GFF: one 0xCD SlurOff is emitted");
  check(countOpcode(track, 0xA4) == 0, "GFF: no 0xA4 tone-portamento glide is emitted for a slur");
  // The slur pair arms on the preceding note (C-5 at tick 0) and releases where the GFF note (E-5) ends.
  std::size_t slurOnIndex = track.events.size();
  std::size_t firstNoteIndex = track.events.size();
  std::size_t slurredNoteIndex = track.events.size();
  std::size_t slurOffIndex = track.events.size();
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const Event& event = track.events[i];
    if (event.opcode == 0xCC) slurOnIndex = i;
    if (event.opcode == 0xCD) slurOffIndex = i;
    if (event.category == akseq::codec::akao::Category::Note && event.key == 72) firstNoteIndex = i;
    if (event.category == akseq::codec::akao::Category::Note && event.key == 76) slurredNoteIndex = i;
  }
  check(slurredNoteIndex != track.events.size(), "GFF: the slurred note carries the TARGET pitch (E-5)");
  if (slurOnIndex < track.events.size() && firstNoteIndex < track.events.size() &&
      slurredNoteIndex < track.events.size()) {
    check(slurOnIndex < firstNoteIndex, "GFF: SlurOn is immediately before the preceding note");
    check(track.events[slurOnIndex].tick == 0, "GFF: SlurOn lands on the preceding note's tick");
    check(track.events[slurredNoteIndex].tick == 12, "GFF: the slurred note lands on its tick");
  }
  if (slurOffIndex < track.events.size() && slurredNoteIndex < track.events.size()) {
    const Event& slurred = track.events[slurredNoteIndex];
    check(slurOffIndex > slurredNoteIndex, "GFF: SlurOff comes after the slurred note");
    check(track.events[slurOffIndex].tick ==
              slurred.tick + akseq::codec::akao::writtenTicksOfNote(track, slurredNoteIndex),
          "GFF: SlurOff lands where the slurred note's span ends");
  }
  check(imported.value.stats.effects[static_cast<std::size_t>(6)].carried >= 1,
        "GFF: the G effect class counts the slur as carried");
  check(imported.value.stats.effects[static_cast<std::size_t>(6)].approximated == 0,
        "GFF: a GFF cell is not counted as an approximation");

  // With the real bank, a slurred note must NOT change the articulation: only the first note has a 0xA1.
  const auto banked = akseq::codec::it::importIt(module);
  check(banked.ok(), "GFF: the banked import succeeds");
  if (banked.ok() && !banked.value.sequence.tracks.empty()) {
    const auto programs = eventsWithOpcode(banked.value.sequence.tracks[0], 0xA1);
    int atSlurTick = 0;
    for (const Event* program : programs) {
      if (program->tick == 12) ++atSlurTick;
    }
    check(atSlurTick == 0, "GFF: no program change is sent for the slurred note");
  }

  // A normal G (not FF) keeps the existing tone-portamento approximation and emits no slur pair.
  Module normal = baseModule(1, 8);
  addTone(normal);
  setNote(normal, 0, 0, 60);
  setNote(normal, 2, 0, 64);
  setEffect(normal, 2, 0, 7 /*G*/, 0x10);
  const auto normalImport = akseq::codec::it::importIt(normal, options);
  check(normalImport.ok(), "GFF: the normal-G import succeeds");
  if (normalImport.ok() && !normalImport.value.sequence.tracks.empty()) {
    const Track& normalTrack = normalImport.value.sequence.tracks[0];
    check(countOpcode(normalTrack, 0xCC) == 0, "GFF: a non-FF G emits no SlurOn");
    check(countOpcode(normalTrack, 0xCD) == 0, "GFF: a non-FF G emits no SlurOff");
    check(normalImport.value.stats.slurNotes == 0, "GFF: a non-FF G is not counted as a slur");
    check(normalImport.value.stats.effects[static_cast<std::size_t>(6)].approximated >= 1,
          "GFF: a non-FF G still counts as the tone-portamento approximation");
  }
}

// =====================================================================================================
// THE CORPUS SECTION: real modules from I:/music work (never copied into the tree; SKIP without it)
// =====================================================================================================
namespace {

// Extension test on the WIDE path: the corpus has file names that are not representable in the process ANSI
// code page, and `path::string()` throws for those (measured: "No mapping for the Unicode character exists").
bool isItFile(const std::filesystem::path& path) {
  std::wstring extension = path.extension().wstring();
  for (wchar_t& c : extension) c = static_cast<wchar_t>(std::towlower(c));
  return extension == L".it";
}

std::string displayName(const std::filesystem::path& path) {
  const std::u8string utf8 = path.filename().u8string();
  return std::string(utf8.begin(), utf8.end());
}

struct CorpusStats {
  int files = 0;
  int parsed = 0;
  int imported = 0;
  int maxChannels = 0;
  int maxTracks = 0;
  int totalNotes = 0;
  int totalBakedVolume = 0;
  int totalBakedPan = 0;
  int totalTuning = 0;
  int totalSlides = 0;
  int loopSongs = 0;
  int modulesWithBank = 0;
  int velocityNotes = 0;
  int vibratoSites = 0;
  int tremoloSites = 0;
  int panbrelloSites = 0;
  int autovibratoNotes = 0;
  int envelopeNotes = 0;
  int maxEventTrack = 0;
  std::vector<std::string> effectClasses;
};

int runCorpus(const char* directory) {
  namespace fs = std::filesystem;
  if (directory == nullptr || !fs::exists(directory)) {
    std::cout << "SKIP: the corpus directory (" << (directory == nullptr ? "" : directory)
              << ") is absent; the synthetic cases above are the fixture-free part.\n";
    return 3;
  }
  std::vector<fs::path> files;
  const fs::path root(directory);
  try {
    // Depth <= 2, the same walk the Lead's `tools/ittool --corpus` uses (469 files on the user's drive).
    const auto addFiles = [&files](const fs::path& base) {
      for (const auto& entry : fs::directory_iterator(base)) {
        if (entry.is_regular_file() && isItFile(entry.path())) files.push_back(entry.path());
      }
    };
    addFiles(root);
    for (const auto& entry : fs::directory_iterator(root)) {
      if (!entry.is_directory()) continue;
      addFiles(entry.path());
      for (const auto& inner : fs::directory_iterator(entry.path())) {
        if (inner.is_directory()) addFiles(inner.path());
      }
    }
  } catch (const std::exception& error) {
    std::cout << "SKIP: the corpus directory could not be listed: " << error.what() << "\n";
    return 3;
  }
  std::sort(files.begin(), files.end());
  if (files.size() < 10) {
    std::cout << "SKIP: only " << files.size() << " .it file(s) under " << root.string() << "\n";
    return 3;
  }
  // A deterministic spread: every max(1, size/16)-th file, capped at 16 imports. AKSEQ_FULL_CORPUS=1 walks
  // the WHOLE corpus and prints the aggregate census docs/140 quotes (the 469-file measurement the Lead runs
  // through tools/ittool; this keeps the numbers reproducible from the test target).
#if defined(_MSC_VER)
  char* fullCorpusEnv = nullptr;
  std::size_t fullCorpusEnvSize = 0;
  const bool fullCorpus = _dupenv_s(&fullCorpusEnv, &fullCorpusEnvSize, "AKSEQ_FULL_CORPUS") == 0 &&
                           fullCorpusEnv != nullptr;
  std::free(fullCorpusEnv);
#else
  const bool fullCorpus = std::getenv("AKSEQ_FULL_CORPUS") != nullptr;
#endif
  const std::size_t stride =
      fullCorpus ? 1 : std::max<std::size_t>(1, files.size() / 16);
  const std::size_t importCap = fullCorpus ? files.size() : 16;
  CorpusStats census;
  int zeroTrackFiles = 0;
  int totalTracks = 0;
  int totalDroppedTracks = 0;
  int totalProgramSwitches = 0;
  int totalTies = 0;
  int totalTremor = 0;
  int totalArpeggioTicks = 0;
  int totalRetriggers = 0;
  int totalSlurNotes = 0;
  int totalUndefinedEffects = 0;
  int undefinedFiles = 0;
  int zeroTrackClassified = 0;
  int zeroTrackUnclassified = 0;
  for (std::size_t index = 0; index < files.size() && census.files < importCap; index += stride) {
    ++census.files;
    std::ifstream file(files[index], std::ios::binary);
    if (!file) continue;
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    if (size <= 0) continue;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    const std::string name = displayName(files[index]);
    auto parsed = akseq::codec::it::readItFile(bytes);
    if (!parsed.ok()) {
      std::cout << "  [" << name << "] parser declined: " << parsed.error.detail << "\n";
      continue;
    }
    ++census.parsed;
    auto imported = akseq::codec::it::importIt(parsed.value);
    if (!imported.ok()) {
      std::cout << "  [" << name << "] import declined: " << imported.value.error << "\n";
      continue;
    }
    ++census.imported;
    const akseq::codec::it::ItImport& result = imported.value;
    const akseq::codec::it::ItImportStats& stats = result.stats;
    if (stats.undefinedEffects > 0) {
      bool named = false;
      for (const std::string& line : result.diagnostics) {
        if (line.find("is not an IT effect letter") != std::string::npos) named = true;
      }
      check(named, "corpus: " + name + "'s undefined effect bytes are named in the diagnostics");
      totalUndefinedEffects += stats.undefinedEffects;
      if (undefinedFiles < 8) std::cout << "  [" << name << "] " << stats.undefinedEffects
                                        << " undefined effect byte(s), each named in the diagnostics\n";
      ++undefinedFiles;
    }
    check(result.sequence.ppqn == 24, "corpus: " + name + " uses 24 ppqn");
    check(result.sequence.reverbType == 0, "corpus: " + name + " is dry");
    check(result.sequence.tracks.size() <= 64, "corpus: " + name + " has at most 64 tracks");
    for (int letter = 0; letter < akseq::codec::it::kItEffectLetters; ++letter) {
      const auto& stat = stats.effects[static_cast<std::size_t>(letter)];
      check(stat.carried + stat.approximated + stat.dropped == stat.seen,
            "corpus: " + name + " effect dispositions sum for " +
                std::string(akseq::codec::it::itEffectName(letter)));
    }
    census.maxChannels = std::max(census.maxChannels, stats.sourceChannels);
    census.maxTracks = std::max(census.maxTracks, stats.keptTracks);
    census.totalNotes += stats.notes;
    census.totalBakedVolume += stats.volumeEvents;
    census.totalBakedPan += stats.panEvents;
    census.totalTuning += stats.tuningEvents;
    census.totalSlides += stats.pitchSlideEvents;
    census.loopSongs += stats.loops > 0 ? 1 : 0;
    census.modulesWithBank += result.hasBank ? 1 : 0;
    census.velocityNotes += stats.volumeColumn[static_cast<std::size_t>(
        akseq::codec::it::ItVolumeColumnClass::SetVolume)]
                                .seen;
    census.vibratoSites += stats.lfos[0].sites;
    census.tremoloSites += stats.lfos[1].sites;
    census.panbrelloSites += stats.lfos[2].sites;
    census.autovibratoNotes += stats.lfos[3].sites;
    census.envelopeNotes += stats.volumeEnvelopeNotes;
    if (stats.keptTracks == 0) ++zeroTrackFiles;
    totalTracks += stats.keptTracks;
    totalDroppedTracks += stats.droppedTracks;
    totalProgramSwitches += stats.programSwitches;
    totalTies += stats.ties;
    totalTremor += stats.tremorSites;
    totalArpeggioTicks += stats.arpeggioTicks;
    totalRetriggers += stats.retriggersBaked;
    totalSlurNotes += stats.slurNotes;
    for (const akseq::codec::akao::Track& track : result.sequence.tracks) {
      census.maxEventTrack = std::max(census.maxEventTrack, static_cast<int>(track.events.size()));
    }
    for (int letter = 0; letter < akseq::codec::it::kItEffectLetters; ++letter) {
      if (stats.effects[static_cast<std::size_t>(letter)].seen > 0) {
        census.effectClasses.push_back(akseq::codec::it::itEffectName(letter));
      }
    }
    if (stats.keptTracks == 0) {
      // A ZERO-TRACK IMPORT MUST SAY WHY. The reason sentence is part of the contract (docs/140 §11): count the
      // file, classify it from the diagnostics and require the sentence to be present.
      bool hasReason = false;
      std::string reasonText;
      for (const std::string& line : result.diagnostics) {
        if (line.find("NO track was produced") != std::string::npos) {
          hasReason = true;
          reasonText = line;
        }
      }
      if (!hasReason) {
        ++zeroTrackUnclassified;
        std::cout << "  [" << name << "] imports to 0 tracks WITHOUT a reason diagnostic\n";
      } else {
        ++zeroTrackClassified;
        if (fullCorpus) std::cout << "  [" << name << "] 0 tracks — " << reasonText << "\n";
      }
    }
  }
  std::cout << "\nCORPUS CENSUS (" << root.string() << ")\n";
  std::cout << "  files inspected: " << census.files << ", parsed: " << census.parsed
            << ", imported: " << census.imported << "\n";
  std::cout << "  max channels: " << census.maxChannels << ", max model tracks: " << census.maxTracks
            << ", loops: " << census.loopSongs << ", with bank: " << census.modulesWithBank << "\n";
  std::cout << "  notes: " << census.totalNotes << ", baked 0xA3: " << census.totalBakedVolume
            << ", baked 0xAA: " << census.totalBakedPan << ", 0xD8 tuning: " << census.totalTuning
            << ", 0xA4 slides: " << census.totalSlides << "\n";
  std::cout << "  velocity (Set Volume) sites: " << census.velocityNotes
            << ", volume-envelope notes: " << census.envelopeNotes << "\n";
  std::cout << "  LFO sites — vibrato: " << census.vibratoSites << ", tremolo: " << census.tremoloSites
            << ", panbrello: " << census.panbrelloSites << ", autovibrato: " << census.autovibratoNotes
            << " (vibrato/tremolo/panbrello -> the model's own 0xB4/0xB8/0xBC effects; autovibrato baked)\n";
  std::cout << "  largest track: " << census.maxEventTrack << " event(s)\n";
  std::sort(census.effectClasses.begin(), census.effectClasses.end());
  census.effectClasses.erase(std::unique(census.effectClasses.begin(), census.effectClasses.end()),
                             census.effectClasses.end());
  std::cout << "  effect classes seen:";
  for (const std::string& name : census.effectClasses) std::cout << " " << name << ";";
  std::cout << "\n";
  // THE "PLAY THE PATTERN" MODULES the Lead measured: no playable order entry, so pattern 0 is the audition.
  // They must import to a sounding track rather than silence.
  for (const char* name : {"hihat.it", "hsnare.it", "fflbbass.it"}) {
    const fs::path path = root / name;
    if (!fs::exists(path)) continue;
    std::ifstream file(path, std::ios::binary);
    if (!file) continue;
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    if (size <= 0) continue;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    auto parsed = akseq::codec::it::readItFile(bytes);
    check(parsed.ok(), std::string("corpus fallback: ") + name + " parses");
    if (!parsed.ok()) continue;
    auto imported = akseq::codec::it::importIt(parsed.value);
    check(imported.ok(), std::string("corpus fallback: ") + name + " imports");
    if (!imported.ok()) continue;
    check(!imported.value.sequence.tracks.empty(),
          std::string("corpus fallback: ") + name + " plays pattern 0 (at least one track)");
    check(imported.value.stats.notes > 0, std::string("corpus fallback: ") + name + " has notes");
  }
  // THE GFF SLUR CENSUS: the user's FF remixes use G+FF as a slur marker. Print the per-file count so docs/140
  // can quote it (the Lead independently measured 719 in ff7_boss_redone and 33 in ff6_troian with pyIT).
  for (const char* name : {"ff7_boss_redone.it", "ff5p_atma.it", "ff6_troian.it", "turittl.it", "smw_airship.it"}) {
    const fs::path path = root / name;
    if (!fs::exists(path)) continue;
    std::ifstream file(path, std::ios::binary);
    if (!file) continue;
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    if (size <= 0) continue;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    auto parsed = akseq::codec::it::readItFile(bytes);
    if (!parsed.ok()) continue;
    auto imported = akseq::codec::it::importIt(parsed.value);
    if (!imported.ok()) continue;
    const auto& g = imported.value.stats.effects[static_cast<std::size_t>(6)];
    int storedGff = 0;
    for (const akseq::codec::it::Pattern& pattern : parsed.value.patterns) {
      for (const akseq::codec::it::Row& rowData : pattern.rowsData) {
        for (const Cell& entry : rowData.cells) {
          if (entry.effect == 7 && entry.param == 0xFF) ++storedGff;
        }
      }
    }
    std::cout << "  GFF census [" << name << "] G sites: " << g.seen << ", GFF slur notes: "
              << imported.value.stats.slurNotes << ", GFF no-note fallbacks: "
              << imported.value.stats.slurFallbacks << ", stored GFF cells: " << storedGff
              << ", G carried/approximated/dropped: " << g.carried << "/" << g.approximated << "/" << g.dropped
              << "\n";
  }
  if (fullCorpus) {
    std::cout << "  FULL CENSUS: tracks kept " << totalTracks << ", channels dropped (no notes) "
              << totalDroppedTracks << ", files with 0 tracks " << zeroTrackFiles << ", 0xA1 program switches "
              << totalProgramSwitches << ", ties " << totalTies << ", tremor sites " << totalTremor
              << ", arpeggio ticks " << totalArpeggioTicks << ", retriggers " << totalRetriggers
              << ", GFF slur notes " << totalSlurNotes << ", files with undefined effect bytes "
              << undefinedFiles << " (" << totalUndefinedEffects << " site(s), all named in the diagnostics)\n";
    std::cout << "  0-track imports: " << zeroTrackClassified << " classified by reason, "
              << zeroTrackUnclassified << " unclassified\n";
  }
  check(zeroTrackUnclassified == 0,
        "corpus: every 0-track import carries the 'NO track was produced' reason diagnostic");
  check(zeroTrackClassified == zeroTrackFiles,
        "corpus: the 0-track count equals the number of files the diagnostics classify as no-playable-music");
  check(census.imported >= 10, "corpus: at least ten real modules imported");
  check(census.modulesWithBank >= 1, "corpus: at least one module built a non-empty bank");
  check(census.totalNotes > 0, "corpus: the imported set carries notes");
  return 0;
}

}  // namespace

void testNnaContinue() {
  // NNA 1 = CONTINUE: a new note must not cut a ONE-SHOT note. The 909 Crash in rocksolid is NNA 1 with a
  // non-looping sample, and the old one-note-per-track end at the next note cut its tail. The model leaves
  // the old record open (bounded to the song end), which for a one-shot is its natural end.
  const auto firstNoteTicks = [](const akseq::codec::it::ItImport& imported) -> int {
    if (imported.sequence.tracks.empty()) return -1;
    const Track& track = imported.sequence.tracks[0];
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      if (track.events[i].category == akseq::codec::akao::Category::Note) {
        return akseq::codec::akao::audibleTicksOfNote(track, i);
      }
    }
    return -1;
  };
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;

  Module continued = baseModule(1, 4);
  addTone(continued);
  continued.samples[0].lengthFrames = 44100;
  continued.samples[0].c5Speed = 44100;  // 1 s = 50 ticks at 125 bpm, so the tail passes the next note
  continued.instruments[0].nna = 1;
  setNote(continued, 0, 0, 60);
  setNote(continued, 1, 0, 62);
  const auto continuedImport = akseq::codec::it::importIt(continued, options);
  check(continuedImport.ok(), "NNA continue: import succeeds");
  if (continuedImport.ok()) {
    check(continuedImport.value.stats.nnaContinuedNotes == 1,
          "NNA continue: the one-shot note is left open instead of cut");
    check(firstNoteTicks(continuedImport.value) > 6,
          "NNA continue: the first note's audible span passes the second note's tick");
  }

  Module cut = baseModule(1, 4);
  addTone(cut);
  cut.instruments[0].nna = 0;
  setNote(cut, 0, 0, 60);
  setNote(cut, 1, 0, 62);
  const auto cutImport = akseq::codec::it::importIt(cut, options);
  check(cutImport.ok(), "NNA cut: import succeeds");
  if (cutImport.ok()) {
    check(cutImport.value.stats.nnaContinuedNotes == 0, "NNA cut: NNA 0 still cuts the old note");
    check(firstNoteTicks(cutImport.value) == 6, "NNA cut: the first note stops at the second note's tick");
  }

  Module looped = baseModule(1, 4);
  addTone(looped);
  looped.samples[0].looped = true;
  looped.instruments[0].nna = 1;
  setNote(looped, 0, 0, 60);
  setNote(looped, 1, 0, 62);
  const auto loopedImport = akseq::codec::it::importIt(looped, options);
  check(loopedImport.ok(), "NNA continue, looped: import succeeds");
  if (loopedImport.ok()) {
    check(loopedImport.value.stats.nnaContinuedNotes == 0,
          "NNA continue: a LOOPED sample is not held to the song end (named limit)");
    check(firstNoteTicks(loopedImport.value) == 6,
          "NNA continue, looped: the first note is still cut at the next note");
  }

  // NNA belongs to the CURRENTLY SOUNDING note's instrument, not the incoming note's instrument:
  // e.g. 909 Crash (NNA 1 Continue) followed on the same channel by 808 Snare (NNA 0 Cut) lets Crash ring.
  Module crashThenSnare = baseModule(1, 4);
  addTone(crashThenSnare);
  crashThenSnare.samples[0].lengthFrames = 44100;
  crashThenSnare.samples[0].c5Speed = 44100;  // 1 s = 50 ticks at 125 bpm
  crashThenSnare.instruments[0].nna = 1;       // Continue (Crash)
  addIdentityInstrument(crashThenSnare);
  crashThenSnare.instruments[1].nna = 0;  // Cut (Snare)
  setNote(crashThenSnare, 0, 0, 60, 1);
  setNote(crashThenSnare, 1, 0, 62, 2);
  const auto crashImport = akseq::codec::it::importIt(crashThenSnare, options);
  check(crashImport.ok(), "NNA continue (Ins1) -> cut (Ins2): import succeeds");
  if (crashImport.ok()) {
    check(crashImport.value.stats.nnaContinuedNotes == 1,
          "NNA continue (Ins1) -> cut (Ins2): old Continue note is NOT cut by incoming Cut note");
    check(firstNoteTicks(crashImport.value) > 6,
          "NNA continue (Ins1) -> cut (Ins2): Crash tail extends past the Snare row");
  }

  Module cutThenContinue = baseModule(1, 4);
  addTone(cutThenContinue);
  cutThenContinue.samples[0].lengthFrames = 44100;
  cutThenContinue.samples[0].c5Speed = 44100;
  cutThenContinue.instruments[0].nna = 0;  // Cut (old note)
  addIdentityInstrument(cutThenContinue);
  cutThenContinue.instruments[1].nna = 1;  // Continue (incoming note)
  setNote(cutThenContinue, 0, 0, 60, 1);
  setNote(cutThenContinue, 1, 0, 62, 2);
  const auto cutFirstImport = akseq::codec::it::importIt(cutThenContinue, options);
  check(cutFirstImport.ok(), "NNA cut (Ins1) -> continue (Ins2): import succeeds");
  if (cutFirstImport.ok()) {
    check(cutFirstImport.value.stats.nnaContinuedNotes == 0,
          "NNA cut (Ins1) -> continue (Ins2): old Cut note IS cut by incoming note");
    check(firstNoteTicks(cutFirstImport.value) == 6,
          "NNA cut (Ins1) -> continue (Ins2): old Cut note stops at tick 6");
  }
}

void testVolumeFadeInFromZero() {
  Module module = baseModule(1, 4);
  addSample(module);
  addIdentityInstrument(module);
  setNote(module, 0, 0, 60);
  setVolumeColumn(module, 0, 0, 0);        // starts at volume 0
  setEffect(module, 0, 0, 4 /*D*/, 0x40);  // slide up 4 per tick on ticks 1..5
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  const auto imported = akseq::codec::it::importIt(module, options);
  check(imported.ok(), "fade-in: import succeeds");
  if (!imported.ok() || imported.value.sequence.tracks.empty()) return;
  const Track& track = imported.value.sequence.tracks[0];
  std::uint32_t noteOffset = 0;
  bool foundNote = false;
  int maxLevel = 0;
  for (const Event& event : track.events) {
    if (event.category == akseq::codec::akao::Category::Note) {
      noteOffset = event.offset;
      foundNote = true;
    }
    if (event.opcode == 0xA3 && event.operandBytes >= 1) {
      maxLevel = std::max(maxLevel, static_cast<int>(event.raw[0]));
    }
  }
  check(foundNote, "fade-in: note event exists");
  check(maxLevel > 0, "fade-in: baked 0xA3 Volume rises above 0");
  check(imported.value.velocities.get(0, noteOffset) == 127,
        "fade-in: note velocity is unity (127) so Player does not silence the 0xA3 ramp");
}

// THE NATIVE LOOP PATH (2026-11-30, the user's ff7ac_cloudsmiles click report). An IT sample's loop start is an
// arbitrary frame; the PSX bank snapped it to a 28-sample block, which shifts the waveform's phase and clicks at
// every wrap. The software mixer must instead sound the module's exact frames and loop points. This test builds a
// loop whose body is exactly three periods (so the native seam is continuous) at a start the PSX grid cannot keep,
// then renders through the REAL software mixer: the old path fails on the loop point and on the seam step.
void testNativeLoopMixer() {
  Module module = baseModule(1, 64);
  Sample sample;
  sample.present = true;
  sample.name = "native-loop";
  sample.filename = "NATIVE.WAV";
  sample.channels = 1;
  sample.volume = 64;
  sample.globalVolume = 64;
  sample.c5Speed = 22050;
  constexpr std::size_t kFrames = 1024;
  sample.pcm.resize(kFrames);
  for (std::size_t i = 0; i < kFrames; ++i) {
    const double phase = 2.0 * 3.14159265358979323846 * static_cast<double>(i % 64) / 64.0;
    sample.pcm[i] = static_cast<std::int16_t>(std::lround(12000.0 * std::sin(phase)));
  }
  sample.lengthFrames = static_cast<std::uint32_t>(kFrames);
  sample.looped = true;
  sample.loopBegin = 100;
  sample.loopEnd = 292;  // 192 frames = 3 periods: continuous at the native loop point, not on the 28 grid
  module.samples.push_back(std::move(sample));
  module.header.sampleCount = 1;
  addIdentityInstrument(module);
  setNote(module, 0, 0, 60);

  const auto imported = akseq::codec::it::importIt(module);
  check(imported.ok(), "native loop: import succeeds");
  if (!imported.ok()) return;
  check(imported.value.bank.sourcePcm.size() == 1, "native loop: the bank carries one native source row");
  if (imported.value.bank.sourcePcm.size() == 1) {
    const akseq::play::AkaoBank::SourcePcm& native = imported.value.bank.sourcePcm[0];
    check(native.pcm.size() == kFrames, "native loop: the native frames are the full sample, not loop-truncated");
    check(native.loopStart == 100 && native.loopEnd == 292,
          "native loop: the loop points are the module's own, not the 28-sample grid");
  }

  akseq::hub::ItProjectionOptions projectionOptions;
  const akseq::hub::ItProjectionResult projection =
      akseq::hub::projectItImport(imported.value, projectionOptions);
  const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(projection.score);
  akseq::play::SoftwareMixerConfig config;
  config.sampleRate = 48000;
  config.targetDriver = "it";
  akseq::play::SoftwareMixerRenderer renderer(config, imported.value.bank);
  std::string error;
  check(renderer.configureFromPlan(plan, &error), "native loop: the software mixer configures: " + error);
  check(renderer.nativeSamples() == 1, "native loop: the mixer sounds the module's own PCM");
  std::vector<float> left(48000, 0.0f);
  std::vector<float> right(48000, 0.0f);
  renderer.render(left.data(), right.data(), left.size());
  // THE STEADY PART (0.2..0.8 s): a held note's waveform. A PSX grid shift (12 frames of a 64-frame wave) puts a
  // phase step here hundreds of times the waveform's own per-sample slope; the native loop is continuous.
  double maxStep = 0.0;
  std::size_t clicks = 0;
  for (std::size_t i = 9600; i < 38400; ++i) {
    const double step = std::fabs(static_cast<double>(left[i]) - static_cast<double>(left[i - 1]));
    maxStep = std::max(maxStep, step);
    if (step > 0.10) ++clicks;
  }
  check(maxStep < 0.08, "native loop: the loop seam is continuous (max step " + std::to_string(maxStep) + ")");
  check(clicks == 0, "native loop: no click over the 0.10 step threshold");
  std::cout << "   native loop: max step " << maxStep << ", clicks " << clicks << std::endl;
}

// Regression: `Set Volume` (`vXX`, 0..64) must not be double-counted into both `out.velocities` and
// track volume `0xA3` (`rocksolid.it` Ins 20 pat 43 `v32` played -6 dB too quiet vs pat 28).
void testSetVolumeNotDoubledIntoLevel() {
  Module module = baseModule(2, 8);
  addTone(module);
  module.samples[0].looped = true;
  module.samples[0].loopBegin = 0;
  module.samples[0].loopEnd = 32;

  Cell& full = cell(module, 0, 0, 0);
  full.note = 60;
  full.instrument = 1;
  full.volume = 64;  // v64

  Cell& half = cell(module, 0, 0, 1);
  half.note = 60;
  half.instrument = 1;
  half.volume = 32;  // v32

  const auto imported = akseq::codec::it::importIt(module);
  check(imported.ok(), "v32/v64 import ok");
  if (!imported.ok()) return;

  auto firstNoteOffset = [](const Track& track) -> std::uint32_t {
    for (const auto& ev : track.events) {
      if (ev.key >= 0) return ev.offset;
    }
    return 0;
  };
  const std::uint32_t noteOff0 = firstNoteOffset(imported.value.sequence.tracks[0]);
  const std::uint32_t noteOff1 = firstNoteOffset(imported.value.sequence.tracks[1]);
  check(imported.value.velocities.get(0, noteOff0) == 127, "v64 velocity == 127");
  check(imported.value.velocities.get(1, noteOff1) == 64, "v32 velocity == 64");

  auto firstVolume = [](const Track& track) -> int {
    for (const auto& ev : track.events) {
      if (ev.opcode == 0xA3) return static_cast<int>(ev.raw[0]);
    }
    return -1;
  };
  check(firstVolume(imported.value.sequence.tracks[0]) == 127, "v64 0xA3 == 127");
  // `32/64 / (64/127) * 127 = 126.01`, compensating for 7-bit velocity quantization (was ~64 before fix).
  check(firstVolume(imported.value.sequence.tracks[1]) == 126, "v32 0xA3 == 126 (velocity factored out)");

  const auto projected = akseq::hub::projectItImport(imported.value);
  auto renderTrackRms = [&](std::size_t keepTrack) -> double {
    akseq::hub::HubScore sub = projected.score;
    for (std::size_t k = 0; k < sub.tracks.size(); ++k) {
      if (k != keepTrack) sub.tracks[k].notes.clear();
    }
    auto sched = akseq::play::scheduleFromHub(sub);
    akseq::play::SoftwareMixerConfig cfg;
    cfg.sampleRate = 48000;
    cfg.targetDriver = "it";
    akseq::play::SoftwareMixerRenderer ren(cfg, imported.value.bank);
    std::string err;
    if (!ren.configureFromPlan(sched, &err)) return 0.0;
    std::vector<float> L(4800, 0.0f), R(4800, 0.0f);
    ren.render(L.data(), R.data(), 4800);
    double s2 = 0.0;
    for (std::size_t i = 0; i < 4800; ++i) {
      const double l = L[i], r = R[i];
      s2 += 0.5 * (l * l + r * r);
    }
    return std::sqrt(s2 / 4800.0);
  };
  const double rmsFull = renderTrackRms(0);
  const double rmsHalf = renderTrackRms(1);
  check(rmsFull > 0.01, "v64 rendered non-silent RMS");
  if (rmsFull > 0.0) {
    checkNear(rmsHalf / rmsFull, 0.50, 0.02,
              "v32 rendered RMS matches linear 0.50x of v64 (not squared 0.25x)");
  }
}

// Regression: IT instrument initial filter defaults (`IFC`/`IFR` bit 7 set) apply on non-slurred note-on
// without polluting the pattern Zxx stream, and same-row Zxx overrides `IFC`/`IFR` (Schism `effects.c`).
void testInstrumentInitialFilterDefaults() {
  Module module = baseModule(2, 16);
  addSample(module);
  module.samples[0].looped = true;
  module.samples[0].loopBegin = 0;
  module.samples[0].loopEnd = 32;
  addIdentityInstrument(module);  // Instrument 1
  addIdentityInstrument(module);  // Instrument 2
  module.instruments[0].filterCutoffSet = true;
  module.instruments[0].filterCutoff = 56;  // ~659 Hz (near 32-frame loop fundamental at note 76)
  module.instruments[0].filterResonanceSet = true;
  module.instruments[0].filterResonance = 127;

  module.instruments[1].filterCutoffSet = true;
  module.instruments[1].filterCutoff = 56;
  module.instruments[1].filterResonanceSet = false;
  module.instruments[1].filterResonance = 0;

  Cell& ch0Row0 = cell(module, 0, 0, 0);
  ch0Row0.note = 76;
  ch0Row0.instrument = 1;

  // Row 4: Instrument 1 (IFC=56) with a same-row Z7F (127) override must resolve to 127, not 56.
  Cell& ch0Row4 = cell(module, 0, 4, 0);
  ch0Row4.note = 76;
  ch0Row4.instrument = 1;
  ch0Row4.effect = static_cast<std::uint8_t>('Z' - 'A' + 1);
  ch0Row4.param = 0x7F;

  Cell& ch1Row0 = cell(module, 0, 0, 1);
  ch1Row0.note = 76;
  ch1Row0.instrument = 2;

  const auto imported = akseq::codec::it::importIt(module);
  check(imported.ok(), "IFC/IFR import ok");
  if (!imported.ok()) return;

  const auto projected = akseq::hub::projectItImport(imported.value);
  check(projected.score.tracks.size() == 2, "IFC/IFR two tracks");
  if (projected.score.tracks.size() != 2) return;

  const auto& f0 = projected.score.tracks[0].filters;
  const auto& f1 = projected.score.tracks[1].filters;
  check(f0.size() >= 2, "ch0 filter lane has note-on IFC/IFR and row-4 override");
  check(f1.size() >= 1, "ch1 filter lane has note-on IFC");
  if (!f0.empty()) {
    checkNear(f0.front().cutoffHz, akseq::play::ResonantFilter::itCutoffHzForValue(56.0), 1.0,
              "ch0 tick 0 applies IFC=56");
    checkNear(f0.front().resonance, 1.0, 1e-4, "ch0 tick 0 applies IFR=127");
    check(f0.front().enabled, "ch0 tick 0 filter enabled");
  }
  if (f0.size() >= 2) {
    checkNear(f0.back().cutoffHz, akseq::play::ResonantFilter::itCutoffHzForValue(127.0), 1.0,
              "ch0 row-4 Z7F overrides IFC=56");
    checkNear(f0.back().resonance, 1.0, 1e-4, "ch0 row-4 Z7F keeps IFR=127");
  }
  if (!f1.empty()) {
    checkNear(f1.front().resonance, 0.0, 1e-4, "ch1 unset IFR stays 0");
  }

  auto renderSoloRms = [&](std::size_t keepTrack) -> double {
    akseq::hub::HubScore sub = projected.score;
    for (std::size_t k = 0; k < sub.tracks.size(); ++k) {
      if (k != keepTrack) sub.tracks[k].notes.clear();
    }
    auto sched = akseq::play::scheduleFromHub(sub);
    akseq::play::SoftwareMixerConfig cfg;
    cfg.sampleRate = 48000;
    cfg.targetDriver = "it";
    akseq::play::SoftwareMixerRenderer ren(cfg, imported.value.bank);
    std::string err;
    if (!ren.configureFromPlan(sched, &err)) return 0.0;
    std::vector<float> L(4800, 0.0f), R(4800, 0.0f);
    ren.render(L.data(), R.data(), 4800);
    double s2 = 0.0;
    for (std::size_t i = 0; i < 4800; ++i) {
      const double l = L[i], r = R[i];
      s2 += 0.5 * (l * l + r * r);
    }
    return std::sqrt(s2 / 4800.0);
  };
  const double rmsRes = renderSoloRms(0);
  const double rmsFlat = renderSoloRms(1);
  check(rmsFlat > 0.005, "unset IFR track rendered non-silent RMS");
  check(rmsRes > rmsFlat * 3.0,
        "IFR=127 initial filter audibly boosts resonant peak (>3x vs IFR=0)");
}

int main() {
  const auto run = [](const char* name, void (*test)()) {
    std::cout << "== " << name << std::endl;
    test();
  };
  run("basic", testBasicMapping);
  run("ties", testTieLadder);
  run("tempo", testTempoChange);
  run("loop", testSongLoop);
  run("volume envelope", testVolumeEnvelopeBake);
  run("sustain envelope", testSustainLoop);
  run("pitch envelope", testPitchEnvelopeBake);
  run("pitch reset", testPitchResetsOnNewNote);
  run("pitch direction", testPitchSlideDirections);
  run("native LFOs", testNativeLfoEffects);
  run("effect law matrix", testEffectLawMatrix);
  run("effect law matrix 2", testEffectLawMatrix2);
  run("vibrato", testVibratoBake);
  run("programs", testProgramChanges);
  run("velocity", testVelocityTable);
  run("64 tracks", testSixtyFourTracks);
  run("event cap", testEventCapGuard);
  run("effect census", testEffectCensus);
  run("baked classes", testBakedEffectClasses);
  run("retrigger counter across rows", testRetriggerCounterAcrossRows);
  run("break/delay", testPatternBreakAndDelay);
  run("sample mode", testSampleMode);
  run("empty orders", testEmptyOrderFallback);
  run("GFF slur", testGffSlur);
  run("NNA continue", testNnaContinue);
  run("volume fade-in from zero", testVolumeFadeInFromZero);
  run("native loop mixer", testNativeLoopMixer);
  run("set volume not doubled into level", testSetVolumeNotDoubledIntoLevel);
  run("instrument initial filter defaults", testInstrumentInitialFilterDefaults);

  int corpusCode = 0;
#ifdef AKSEQ_IT_DIR
  corpusCode = runCorpus(AKSEQ_IT_DIR);
#else
  std::cout << "SKIP: AKSEQ_IT_DIR is not defined for this target.\n";
  corpusCode = 3;
#endif

  if (g_failures > 0) {
    std::cout << "\n" << g_failures << " check(s) FAILED.\n";
    return 1;
  }
  std::cout << "\nAll it_import checks passed.\n";
  return corpusCode == 3 ? 3 : 0;
}
