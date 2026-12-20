// Akao Sequencer — N64 MML "Audioseq" sequence-only import: synthetic, fixture-free gate (docs/168 §168.4 N1).
//
// WHAT THIS GATE IS. The canonical-model mapping of docs/167 §167.2.7: a neutral `MmlSequence` (the parser's
// output shape, mml_seq.h) becomes the canonical `codec::akao::Sequence`, with every fact the model cannot
// carry counted and NAMED. The fixtures here are CONSTRUCTED `MmlSequence` VALUES, not parser output and not
// game data: the walker lands in a parallel increment, and the mapping's contract must be testable — and
// falsifiable — without it. There are no fixture files, so this gate runs on any clone and never SKIPs.
//
// WHAT EACH SECTION WOULD CATCH IF IT WERE ABSENT (the header discipline of tests/nds_import.cpp:14-20):
//   [1] refusals: an import that guesses the ABI from a mismatched table. The mapping needs the ABI's own
//       timing/instrument space; docs/167 §167.2.3 says refuse by name, never by order.
//   [2] the song fixture: the canonical-model invariants of docs/168 §168.4 item 7 — driver == Akao, every
//       note has key >= 0 and duration >= 1, the tempo 0xE8 operand is lround(BPM*214.998204) (not the V3.x
//       divisor, which is a different number and is asserted against here), the velocity bake lands on the
//       docs/166 §4.6 squared law, the channel level/pan/reverb/legato state reaches every track of its
//       channel, the loop pair is where the caller put it, and the bank is EMPTY with a report line saying so.
//   [3] the report: the ORDERED exact line set. Deleting a line, changing a count or reordering the report
//       fails here by index — the check that keeps G2/G3/G5/G6/G9/G10/G11/G13 from silently disappearing
//       (docs/168 §168.3/§168.6 item 3's accounting requirement, applied to N1).
//   [4] the deliberate breaks: a wrong tempo divisor and a dropped velocity bake are both checked by name.
//       If the mapping used 218.453333 (the V3.x divisor) the "wrong divisor" line fails; if the velocity bake
//       were dropped, the A8 32 assertion at the velocity-64 note fails naming P1. Those two are the traps the
//       NDS round paid for (docs/121 §4.6/§4.7).
//   [5] bakeVelocity=false: proves the bake is actually doing something (with it off there are no A8 events and
//       the report says the velocities are counted only) — a "bake" that emits nothing in both modes is dead.
//   [6] gap accounting: every counted-not-carried class has its own line and its counter; the sorted generic
//       "not carried" line names the mute/unknown classes. Exact report set, counted stats, dropped total.
//   [7] layer policy/ceiling/suppressed/invalid loop: G12's mapping-and-report, the format's key-suppression
//       law, and the refusal to invent a loop from an unusable window.
//   [8] the ties: a gate longer than the model's longest note byte becomes a note plus a Tie chain (the model
//       has no other way to hold a note; a dropped tie is a clipped note).
//   [10] the N1c FULL SET-IMAGE import (the hole this section closes): the sequence-only mapper above was
//       fully tested while `importN64Set` - the bank path, its degraded shape, its named refusals and the
//       `InputBytes` driver route - had no fixture-free gate at all. The section builds synthetic `.m64` /
//       `.aseq` streams, a synthetic `.ctl`/`.tbl` pair and a Zelda64 Audiobank/Audiotable in-test, then
//       pins: the SM64 bank actually built (articulations, transcoded sample bytes, program mapping), the
//       Zelda64 bank actually built AND the Zelda64 degraded shape as an exact named report line (never a
//       refusal, never silence), the ordered full-set report line set (the contract in n64_import.h), every
//       structural refusal by base::Code AND detail substring, the driver-route equivalence the GUI uses,
//       and the deliberate breaks that make the program-mapping and hasBank pins falsifiable.
//
// Exit 0 pass / 1 fail (never 3: this target is fixture-free, a SKIP would be a vacuous pass - docs/04 §4.5).

#include "akseq/codec/n64/n64_import.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/hub/document.h"

#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;
using akseq::codec::n64::buildSetImage;
using akseq::codec::n64::decodeMmlSequence;
using akseq::codec::n64::describeSoundfont;
using akseq::codec::n64::importN64SequenceOnly;
using akseq::codec::n64::importN64Set;
using akseq::codec::n64::kMmlSectionChannel;
using akseq::codec::n64::kMmlSectionLayer;
using akseq::codec::n64::kMmlSectionSequence;
using akseq::codec::n64::MmlAbi;
using akseq::codec::n64::MmlAbiId;
using akseq::codec::n64::MmlChannel;
using akseq::codec::n64::MmlCommand;
using akseq::codec::n64::MmlCommandKind;
using akseq::codec::n64::MmlDecodeOptions;
using akseq::codec::n64::MmlDecodeStats;
using akseq::codec::n64::MmlLayer;
using akseq::codec::n64::MmlOpRule;
using akseq::codec::n64::MmlSequence;
using akseq::codec::n64::MmlTempo;
using akseq::codec::n64::N64BankModel;
using akseq::codec::n64::N64DescriptorEntry;
using akseq::codec::n64::N64DescriptorKind;
using akseq::codec::n64::N64DescriptorTable;
using akseq::codec::n64::N64Import;
using akseq::codec::n64::N64ImportOptions;
using akseq::codec::n64::N64SetImage;
using akseq::codec::n64::N64SetInput;
using akseq::codec::n64::N64BlobKind;
using akseq::codec::n64::parseSetImage;
using akseq::codec::n64::parseSoundfont;
using akseq::codec::n64::resolveSampleSpan;
using akseq::codec::n64::serializeAudioTables;
using akseq::codec::n64::SoundfontDescriptor;
using akseq::codec::n64::SoundfontSample;

int gPassed = 0;
int gFailed = 0;

void check(bool condition, const std::string& what) {
  ++(condition ? gPassed : gFailed);
  std::printf("  %s: %s\n", condition ? "PASS" : "FAIL", what.c_str());
}

void checkEq(long long got, long long want, const std::string& what) {
  if (got == want) {
    ++gPassed;
    std::printf("  PASS: %s (got %lld)\n", what.c_str(), got);
    return;
  }
  ++gFailed;
  std::printf("  FAIL: %s: expected %lld got %lld\n", what.c_str(), want, got);
}

void checkNear(double got, double want, double tolerance, const std::string& what) {
  if (std::fabs(got - want) <= tolerance) {
    ++gPassed;
    std::printf("  PASS: %s\n", what.c_str());
    return;
  }
  ++gFailed;
  std::printf("  FAIL: %s: expected %.6f got %.6f\n", what.c_str(), want, got);
}

// THE PARSER-FIELD TRAIT, mirrored from n64_import.cpp. The parser increment appends `commands` vectors to
// MmlChannel/MmlSequence; until that lands the mapper falls back to layer lists by `section`. The fixtures are
// placed through the same trait, so this file compiles and asserts the SAME expected model on either header
// state (the importer dedupes both sources, and the expected stats/report do not depend on the storage).
template <class T, class = void>
struct HasCommandsField : std::false_type {};

template <class T>
struct HasCommandsField<T, std::void_t<decltype(std::declval<const T&>().commands)>> : std::true_type {};

void placeChannelCommands(MmlChannel& channel, MmlLayer& fallback, const std::vector<MmlCommand>& commands) {
  if constexpr (HasCommandsField<MmlChannel>::value) {
    channel.commands = commands;
  } else {
    fallback.commands.insert(fallback.commands.end(), commands.begin(), commands.end());
  }
}

void placeSequenceCommands(MmlSequence& mml, MmlLayer& fallback, const std::vector<MmlCommand>& commands) {
  if constexpr (HasCommandsField<MmlSequence>::value) {
    mml.commands = commands;
  } else {
    fallback.commands.insert(fallback.commands.end(), commands.begin(), commands.end());
  }
}

// ---- fixture builders ---------------------------------------------------------------------------
MmlAbi abiOf(MmlAbiId id) {
  MmlAbi abi;
  abi.id = id;
  abi.name = {};  // the version-text fallback to the id is part of what is asserted (a hand-built table)
  return abi;
}

MmlCommand commandOf(MmlCommandKind kind, std::int32_t tick, std::uint8_t section,
                     std::initializer_list<int> args = {}) {
  MmlCommand command;
  command.kind = kind;
  command.tick = tick;
  command.section = section;
  command.argCount = static_cast<std::uint8_t>(args.size());
  std::size_t index = 0;
  for (const int arg : args) {
    if (index < command.args.size()) command.args[index++] = static_cast<std::uint8_t>(arg & 0xFF);
  }
  return command;
}

MmlCommand layerNote(std::int32_t tick, int key, int gate, int velocity) {
  MmlCommand command = commandOf(MmlCommandKind::Note, tick, kMmlSectionLayer);
  command.key = key;
  command.gateTicks = gate;
  command.velocity = velocity;
  return command;
}

MmlCommand channelCommand(MmlCommandKind kind, std::int32_t tick, std::initializer_list<int> args = {}) {
  return commandOf(kind, tick, kMmlSectionChannel, args);
}

MmlCommand sequenceCommand(MmlCommandKind kind, std::int32_t tick,
                           std::initializer_list<int> args = {}) {
  return commandOf(kind, tick, kMmlSectionSequence, args);
}

// [2] THE SONG FIXTURE. Two channels, two layers, five notes, two tempo points, and one of each carried effect
// class:
//   ch0/0   notes 60/62/64 (velocities 100/64/100, gates 24) at ticks 0/24/48; channel Gain 8 (UQ4.4 0.5),
//           Pan 32, Reverb send 64, Legato at 24; a sequence-level master Volume 100 at tick 24.
//   ch1/0   notes 48 (vel 127, gate 48) at 0 and 50 (no velocity field, gate 24) at 48.
//   tempo   120 BPM at 0, 150 BPM at 48. Caller loop 24..72 (infinite).
// Hand-computed expectations are in the test body; the A8 bake 100 -> 79 and 64 -> 32 is the docs/166 §4.6 law.
MmlSequence buildSong() {
  MmlSequence mml;
  mml.abi = MmlAbiId::Sm64;
  mml.tempo.push_back(MmlTempo{0, 120});
  mml.tempo.push_back(MmlTempo{48, 150});
  mml.endTick = 72;

  MmlChannel ch0;
  ch0.index = 0;
  ch0.present = true;
  ch0.priority = 3;   // stated: the G2/P2 count
  ch0.program = 5;    // stated: the N2 deferral line
  ch0.soundfont = -1;
  ch0.endTick = 72;
  MmlLayer ch0Layer;
  ch0Layer.index = 0;
  ch0Layer.endTick = 72;
  ch0Layer.commands.push_back(layerNote(0, 60, 24, 100));
  ch0Layer.commands.push_back(layerNote(24, 62, 24, 64));
  ch0Layer.commands.push_back(layerNote(48, 64, 24, 100));
  ch0.layers.push_back(std::move(ch0Layer));

  MmlChannel ch1;
  ch1.index = 1;
  ch1.present = true;
  ch1.priority = 0;
  ch1.program = -1;
  ch1.soundfont = -1;
  ch1.endTick = 72;
  MmlLayer ch1Layer;
  ch1Layer.index = 0;
  ch1Layer.endTick = 72;
  ch1Layer.commands.push_back(layerNote(0, 48, 48, 127));
  ch1Layer.commands.push_back(layerNote(48, 50, 24, -1));
  ch1.layers.push_back(std::move(ch1Layer));

  mml.channels.push_back(std::move(ch0));
  mml.channels.push_back(std::move(ch1));

  placeChannelCommands(mml.channels[0], mml.channels[0].layers[0],
                       {channelCommand(MmlCommandKind::Gain, 0, {8}),
                        channelCommand(MmlCommandKind::Pan, 0, {32}),
                        channelCommand(MmlCommandKind::Reverb, 0, {64}),
                        channelCommand(MmlCommandKind::Legato, 24)});
  // The sequence-level master volume: 127 -> 100 at tick 24 (a MULTIPLICAND over the per-track volume).
  placeSequenceCommands(mml, mml.channels[0].layers[0],
                        {sequenceCommand(MmlCommandKind::Volume, 24, {100})});
  return mml;
}

N64ImportOptions songOptions() {
  N64ImportOptions options;
  options.loopStartTick = 24;
  options.loopEndTick = 72;
  options.loopPasses = 0;
  return options;
}

// ---- model accessors ----------------------------------------------------------------------------
std::vector<const Event*> eventsWithOpcode(const Track& track, std::uint8_t opcode) {
  std::vector<const Event*> events;
  for (const Event& event : track.events) {
    if (event.opcode == opcode) events.push_back(&event);
  }
  return events;
}

int countOpcode(const Track& track, std::uint8_t opcode) {
  return static_cast<int>(eventsWithOpcode(track, opcode).size());
}

std::size_t indexOfOpcode(const Track& track, std::uint8_t opcode) {
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].opcode == opcode) return i;
  }
  return track.events.size();
}

std::vector<std::array<int, 3>> noteSpans(const Track& track) {
  std::vector<std::array<int, 3>> spans;
  for (const Event& event : track.events) {
    if (event.category == Category::Note) {
      spans.push_back({event.tick, event.key, event.duration});
    }
  }
  return spans;
}

void checkNoteSpans(const Track& track, const std::vector<std::array<int, 3>>& want,
                    const std::string& what) {
  const std::vector<std::array<int, 3>> got = noteSpans(track);
  if (got.size() != want.size()) {
    ++gFailed;
    std::printf("  FAIL: %s: note count expected %zu got %zu\n", what.c_str(), want.size(), got.size());
    return;
  }
  for (std::size_t i = 0; i < want.size(); ++i) {
    const bool ok = got[i][0] == want[i][0] && got[i][1] == want[i][1] && got[i][2] == want[i][2];
    if (ok) {
      ++gPassed;
      continue;
    }
    ++gFailed;
    std::printf("  FAIL: %s: note %zu expected (tick %d, key %d, dur %d) got (tick %d, key %d, dur %d)\n",
                what.c_str(), i, want[i][0], want[i][1], want[i][2], got[i][0], got[i][1], got[i][2]);
  }
}

void checkReport(const std::vector<std::string>& got, const std::vector<std::string>& want,
                 const std::string& what) {
  checkEq(static_cast<long long>(got.size()), static_cast<long long>(want.size()),
          what + ": report line count");
  const std::size_t common = std::min(got.size(), want.size());
  for (std::size_t i = 0; i < common; ++i) {
    if (got[i] == want[i]) {
      ++gPassed;
      continue;
    }
    ++gFailed;
    std::printf("  FAIL: %s: report line %zu\n    expected: %s\n    got:      %s\n", what.c_str(), i + 1,
                want[i].c_str(), got[i].c_str());
  }
}

// ---- [2] the song: canonical-model invariants, the report set, the deliberate breaks -------------
std::vector<std::string> songReport() {
  return {
      "source: N64 MML (sm64 ABI), sequence-only import: 2 channel(s), 2 layer(s), 10 command(s), end tick 72",
      "bank: EMPTY (sequence-only; the N64 soundfont/transcode step is a later increment) - the model carries "
      "no articulations, so this document has structure but sounds nothing",
      "tracks: Flatten maps each (channel, layer) with notes to its own model track: 2 track(s) from 2 "
      "channel(s)",
      "tempo: 2 0xE8 period event(s) from the source's BPM map (operand = round(BPM * 214.998204), the FF7 "
      "driver's own divisor; both grids are 48 ticks/beat, so no rescale)",
      "velocity: 4 source velocity field(s) baked into 0xA8 Expression (round(127 * (v/127)^2) at each note, "
      "emitted on change; the canonical model has no per-note velocity - P1/G1) - 3 0xA8 event(s) emitted",
      "effects carried: volume 3 (0xA3, master volume and UQ4.4 gain folded), pan 1 (0xAA), reverb send 2 "
      "(0xC2/0xC3/0xEA), legato 1 (0xD0/0xD1)",
      "reverb: the source's per-channel send is carried; the N64 AL aux-bus algorithm and curve are not the "
      "PS1 preset network, so the character is the target's preset (G3/P3); the sequence header names preset 4 "
      "so the send can sound, and the user can change it in DSP Reverb",
      "priority: 1 channel(s) state a note priority; carried into the hub priority lane "
      "(notePriority/releasePriority) for the N64 engine's note-pool allocation law (docs/200 §200.17)",
      "program: 1 channel(s) select an instrument/soundfont; the N64 bank is not built in this increment, so "
      "no 0xA1 ProgramChange is emitted (N2)",
      "loop: the caller-supplied song-level loop at ticks 24..72 is written as a 0xC8 LoopStart plus 0xCA "
      "LoopAgain pair on all 2 track(s); the model loops per track and the source's per-channel loops are not "
      "reconstructed here (G6)",
  };
}

void testSong() {
  std::printf("[2] the song fixture: canonical model + ordered report + deliberate breaks\n");
  const MmlSequence mml = buildSong();
  const auto imported = importN64SequenceOnly(mml, abiOf(MmlAbiId::Sm64), songOptions());
  check(imported.ok(), "song: import succeeds");
  if (!imported.ok()) {
    std::printf("  FAIL: song: import error %s: %s\n", akseq::base::codeName(imported.error.code),
                imported.error.detail.c_str());
    return;
  }
  const N64Import& result = imported.value;
  const Sequence& sequence = result.sequence;

  // docs/168 §168.4 item 7: the canonical-model invariants.
  check(sequence.driver == SourceDriver::Akao, "song: sequence.driver == SourceDriver::Akao");
  checkEq(sequence.ppqn, 48, "song: ppqn is the model's 48");
  checkEq(static_cast<long long>(sequence.tracks.size()), 2, "song: two model tracks");
  checkEq(static_cast<long long>(sequence.trackBits), 3, "song: trackBits covers both tracks");
  checkEq(static_cast<long long>(sequence.noteCount), 5, "song: sequence.noteCount");
  checkEq(static_cast<long long>(sequence.tracks[0].events.back().opcode), 0xA0,
          "song: track 0 terminates at 0xA0 End");
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category != Category::Note) continue;
      if (event.key < 0 || event.duration < 1) {
        ++gFailed;
        std::printf("  FAIL: song: note at tick %d has key %d duration %d (must be key >= 0, duration >= 1)\n",
                    event.tick, event.key, event.duration);
        return;
      }
    }
  }
  check(true, "song: every note event has key >= 0 and duration >= 1");

  // The empty-bank contract (docs/168 N1: "no bank, no sound").
  check(!result.hasBank, "song: hasBank == false (sequence-only)");
  check(result.bank.empty(), "song: bank is EMPTY");
  check(result.bank.articulations.empty() && result.bank.samples.empty(),
        "song: no articulations and no samples");
  check(result.bankLabel == "N64 sample bank (EMPTY: sequence-only import, bank not built)",
        "song: bankLabel says the bank is not built");
  check(result.versionText == "N64 MML (sm64 ABI)", "song: versionText names the ABI");
  check(result.gameName.empty(), "song: gameName is empty (no set/ROM layer in N1)");
  check(result.abi == MmlAbiId::Sm64, "song: result.abi records the ABI");

  // The census.
  checkEq(result.stats.sourceChannels, 2, "song: sourceChannels");
  checkEq(result.stats.sourceLayers, 2, "song: sourceLayers");
  checkEq(result.stats.sourceCommands, 10, "song: sourceCommands (layer + channel + sequence)");
  checkEq(result.stats.sourceNotes, 5, "song: sourceNotes");
  checkEq(result.stats.keptTracks, 2, "song: keptTracks");
  checkEq(result.stats.droppedTracks, 0, "song: droppedTracks");
  checkEq(result.stats.droppedLayerNotes, 0, "song: droppedLayerNotes");
  checkEq(result.stats.notes, 5, "song: notes");
  checkEq(result.stats.ties, 0, "song: ties");
  checkEq(result.stats.tempoEvents, 2, "song: tempoEvents");
  checkEq(result.stats.expressionEvents, 3, "song: expressionEvents (the velocity bake)");
  checkEq(result.stats.velocityBakedNotes, 4, "song: velocityBakedNotes");
  checkEq(result.stats.volumeEvents, 3, "song: volumeEvents (gain fold + master fold)");
  checkEq(result.stats.panEvents, 1, "song: panEvents");
  checkEq(result.stats.reverbSendEvents, 2, "song: reverbSendEvents (C2 + EA)");
  checkEq(result.sequence.reverbType, 4,
          "song: the target preset is named so the carried send is audible (G3/Q6)");
  checkEq(result.stats.legatoEvents, 1, "song: legatoEvents");
  checkEq(result.stats.priorityEvents, 1, "song: priorityEvents (the channel summary)");
  checkEq(result.stats.programSites, 1, "song: programSites (deferred to N2)");
  checkEq(result.stats.loops, 2, "song: loops (one pair per kept track)");
  // `droppedEvents` totals the classes with no canonical home; the priority fact is CARRIED now (docs/200
  // §200.17), so it is no longer dropped.
  checkEq(result.stats.droppedEvents, 0, "song: droppedEvents (priority is carried, not dropped)");
  checkEq(result.stats.emittedEvents, 25, "song: emittedEvents");
  checkNear(result.stats.sequenceSeconds, 0.7, 1e-9,
            "song: sequenceSeconds from the tempo map (0.5 s at 120 + 0.2 s at 150)");

  // Note multisets: tick/key/duration, exactly.
  checkNoteSpans(sequence.tracks[0], {{0, 60, 24}, {24, 62, 24}, {48, 64, 24}}, "song: track 0 notes");
  checkNoteSpans(sequence.tracks[1], {{0, 48, 48}, {48, 50, 24}}, "song: track 1 notes");
  {
    const Event* firstNote = nullptr;
    for (const Event& event : sequence.tracks[0].events) {
      if (event.category == Category::Note) {
        firstNote = &event;
        break;
      }
    }
    if (firstNote != nullptr) {
      checkEq(firstNote->opcode, 3, "song: the first note's opcode = pitch class 0 * 11 + ladder 3");
    } else {
      ++gFailed;
      std::printf("  FAIL: song: track 0 has no note event\n");
    }
  }
  {
    const auto noteEvents = eventsWithOpcode(sequence.tracks[0], 47);
    checkEq(static_cast<long long>(noteEvents.size()), 1, "song: track 0 key 64 uses opcode 4*11+3 = 47");
  }

  // Tempo: the FF7 period law and the 1:1 48-tick grid (docs/168 §168.4 item 7).
  {
    const auto tempo = eventsWithOpcode(sequence.tracks[0], 0xE8);
    checkEq(static_cast<long long>(tempo.size()), 2, "song: two 0xE8 tempo events on the first track");
    if (tempo.size() == 2) {
      checkEq(tempo[0]->tick, 0, "song: tempo 120 at tick 0");
      checkEq(tempo[0]->operand, 25800, "song: 120 BPM -> 0xE8 operand lround(120*214.998204) = 25800");
      checkEq(tempo[0]->operandBytes, 2, "song: 0xE8 carries a 16-bit operand");
      checkEq(tempo[0]->raw[0] | (tempo[0]->raw[1] << 8), 25800,
              "song: 0xE8 operand is little-endian in raw[0..1]");
      checkEq(tempo[1]->tick, 48, "song: tempo 150 at tick 48");
      checkEq(tempo[1]->operand, 32250, "song: 150 BPM -> 0xE8 operand 32250");
      // DELIBERATE BREAK: the V3.x divisor is a DIFFERENT number. If the import ever used it, the operand
      // below would be 26214 and this line fails by name.
      const int v3Operand = static_cast<int>(std::lround(120.0 * 218.453333));
      if (tempo[0]->operand == v3Operand) {
        ++gFailed;
        std::printf("  FAIL: song: DELIBERATE BREAK - tempo 120 BPM produced the V3.x divisor's operand %d; "
                    "the FF7 law is round(BPM * 214.998204) = 25800\n",
                    v3Operand);
      } else {
        ++gPassed;
        std::printf("  PASS: song: DELIBERATE BREAK - the wrong (V3.x) tempo divisor would give %d, so the "
                    "25800 pin really tests the FF7 law\n",
                    v3Operand);
      }
    }
  }

  // Volume/gain fold and the master-volume timeline.
  {
    const auto volume = eventsWithOpcode(sequence.tracks[0], 0xA3);
    checkEq(static_cast<long long>(volume.size()), 2, "song: track 0 has two 0xA3 volume events");
    if (volume.size() == 2) {
      checkEq(volume[0]->tick, 0, "song: gain 8 (UQ4.4 0.5) folds volume 127 -> 64 at tick 0");
      checkEq(volume[0]->operand, 64, "song: 127 * 0.5 = 63.5 -> 64");
      checkEq(volume[1]->tick, 24, "song: master volume 100 changes track 0 at tick 24");
      checkEq(volume[1]->operand, 50, "song: 100 (master) * 0.5 (gain) = 50");
    }
    const auto ch1Volume = eventsWithOpcode(sequence.tracks[1], 0xA3);
    checkEq(static_cast<long long>(ch1Volume.size()), 1,
            "song: track 1 gets the master-volume fold too (one event)");
    if (ch1Volume.size() == 1) checkEq(ch1Volume[0]->operand, 100, "song: track 1 volume 100 at tick 24");
  }

  // Pan / reverb / legato.
  {
    const auto pan = eventsWithOpcode(sequence.tracks[0], 0xAA);
    checkEq(static_cast<long long>(pan.size()), 1, "song: one 0xAA pan event on track 0");
    if (pan.size() == 1) checkEq(pan[0]->operand, 32, "song: pan 32 carried as 0xAA 32");
    checkEq(countOpcode(sequence.tracks[0], 0xC2), 1, "song: 0xC2 ReverbOn once");
    const auto depth = eventsWithOpcode(sequence.tracks[0], 0xEA);
    checkEq(static_cast<long long>(depth.size()), 1, "song: 0xEA ReverbDepth once");
    if (depth.size() == 1) {
      checkEq(depth[0]->operand, 5160, "song: send 64 -> 0xEA depth round(64/127*10240) = 5160");
      checkEq(depth[0]->operandBytes, 2, "song: 0xEA carries the 16-bit depth");
    }
    checkEq(countOpcode(sequence.tracks[0], 0xD0), 1, "song: legato carried as 0xD0 LegatoOn");
    checkEq(countOpcode(sequence.tracks[1], 0xAA) + countOpcode(sequence.tracks[1], 0xC2) +
                countOpcode(sequence.tracks[1], 0xD0),
            0, "song: channel controls do not leak to another channel's track");
  }

  // The velocity bake: 100 -> 79, 64 -> 32, 100 -> 79 on track 0; 127 -> nothing (already the state).
  {
    const auto expression = eventsWithOpcode(sequence.tracks[0], 0xA8);
    checkEq(static_cast<long long>(expression.size()), 3, "song: three 0xA8 events (emitted on change only)");
    if (expression.size() == 3) {
      checkEq(expression[0]->tick, 0, "song: A8 at tick 0");
      checkEq(expression[0]->operand, 79, "song: velocity 100 -> round(127*(100/127)^2) = 79");
      checkEq(expression[1]->tick, 24, "song: A8 at tick 24");
      checkEq(expression[1]->operand, 32, "song: velocity 64 -> round(127*(64/127)^2) = 32");
      checkEq(expression[2]->tick, 48, "song: A8 at tick 48");
      checkEq(expression[2]->operand, 79, "song: velocity 100 back -> 79");
      // DELIBERATE BREAK: if the velocity bake were dropped, the velocity-64 note would keep the previous
      // Expression (79) and this line would fail naming P1.
      if (expression[1]->operand == expression[0]->operand) {
        ++gFailed;
        std::printf("  FAIL: song: DELIBERATE BREAK - the velocity bake is missing (P1): the velocity-64 note "
                    "at tick 24 kept A8 %d instead of baking 32\n",
                    expression[1]->operand);
      } else {
        ++gPassed;
        std::printf("  PASS: song: DELIBERATE BREAK - a dropped velocity bake would leave A8 79; the 32 pin "
                    "catches it\n");
      }
    }
    checkEq(countOpcode(sequence.tracks[1], 0xA8), 0,
            "song: velocity 127 equals the default Expression, so no A8 is emitted");
  }

  // The loop pair: C8 at the caller's start, CA at its end, and the loops flag on every kept track.
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    const Track& track = sequence.tracks[t];
    const std::size_t loopStart = indexOfOpcode(track, 0xC8);
    const std::size_t loopEnd = indexOfOpcode(track, 0xCA);
    const std::string label = "song: track " + std::to_string(t);
    check(loopStart < track.events.size() && loopEnd < track.events.size(), label + " has the loop pair");
    if (loopStart < track.events.size()) {
      checkEq(track.events[loopStart].tick, 24, label + ": C8 LoopStart at tick 24");
      checkEq(track.loopPoint, static_cast<std::uint32_t>(loopStart),
              label + ": Track::loopPoint is the C8 event offset");
    }
    if (loopEnd < track.events.size()) {
      checkEq(track.events[loopEnd].tick, 72, label + ": CA LoopAgain at tick 72");
      checkEq(track.loopEnd, static_cast<std::uint32_t>(loopEnd),
              label + ": Track::loopEnd is the CA event offset");
    }
    check(track.loops, label + ": Track::loops is true");
  }

  // Same-tick ordering: a tempo change precedes its notes, and a volume precedes the note it governs.
  {
    const Track& track = sequence.tracks[0];
    const std::size_t firstNote = indexOfOpcode(track, 3);  // the tick-0 note
    check(firstNote > 0, "song: the first note is not the first event at its tick");
    if (firstNote > 0) {
      bool volumeBefore = false;
      for (std::size_t i = 0; i < firstNote; ++i) {
        if (track.events[i].opcode == 0xA3) volumeBefore = true;
      }
      check(volumeBefore, "song: 0xA3 Volume precedes the note at tick 0");
    }
  }

  // The ordered report set, exactly.
  checkReport(result.stats.diagnostics, songReport(), "song");

  // Determinism: the same value in gives the same value out, report and events included.
  const auto again = importN64SequenceOnly(mml, abiOf(MmlAbiId::Sm64), songOptions());
  check(again.ok(), "song: a second import succeeds");
  if (again.ok()) {
    check(again.value.stats.diagnostics == result.stats.diagnostics,
          "song: the report is deterministic");
    check(again.value.sequence.tracks.size() == sequence.tracks.size(),
          "song: the track count is deterministic");
    bool same = true;
    for (std::size_t t = 0; t < sequence.tracks.size() && same; ++t) {
      const Track& a = sequence.tracks[t];
      const Track& b = again.value.sequence.tracks[t];
      if (a.events.size() != b.events.size()) {
        same = false;
        break;
      }
      for (std::size_t i = 0; i < a.events.size(); ++i) {
        if (a.events[i].opcode != b.events[i].opcode || a.events[i].tick != b.events[i].tick ||
            a.events[i].operand != b.events[i].operand) {
          same = false;
          break;
        }
      }
    }
    check(same, "song: the emitted event stream is deterministic");
  }
}

// ---- [5] the bake switch: prove the bake is doing something -------------------------------------
void testBakeOff() {
  std::printf("[5] bakeVelocity=false: the velocity bake is opt-out and reported\n");
  N64ImportOptions options = songOptions();
  options.bakeVelocity = false;
  const auto imported = importN64SequenceOnly(buildSong(), abiOf(MmlAbiId::Sm64), options);
  check(imported.ok(), "bake-off: import succeeds");
  if (!imported.ok()) return;
  const N64Import& result = imported.value;
  checkEq(countOpcode(result.sequence.tracks[0], 0xA8), 0, "bake-off: no 0xA8 events are emitted");
  checkEq(countOpcode(result.sequence.tracks[1], 0xA8), 0, "bake-off: track 1 has no 0xA8 either");
  checkEq(result.stats.expressionEvents, 0, "bake-off: expressionEvents is zero");
  checkEq(result.stats.velocityBakedNotes, 4, "bake-off: the source velocities are still counted");
  // THE VELOCITY IS IN ONE PLACE ONLY (docs/200 §200.5.1): with the bake on, 0xA8 Expression carries the source
  // velocity, so the note-velocity LANE must stay neutral - a Player that applies both attenuates by
  // expression x (v/127)^2, which measured 3-8 dB too quiet on OoT's low-velocity passages. The lane carries the
  // value only when the bake is off.
  {
    const N64Import& baked = importN64SequenceOnly(buildSong(), abiOf(MmlAbiId::Sm64), songOptions()).value;
    int bakedLaneValues = 0;
    for (std::size_t t = 0; t < baked.sequence.tracks.size(); ++t) {
      for (const Event& event : baked.sequence.tracks[t].events) {
        if (event.category != Category::Note) continue;
        if (baked.velocities.get(static_cast<std::uint8_t>(t), event.offset) !=
            akseq::edit::NoteVelocities::kDefault) {
          ++bakedLaneValues;
        }
      }
    }
    checkEq(static_cast<long long>(bakedLaneValues), 0,
            "the bake writes Expression only: no note-velocity lane entry survives");
  }
  const std::vector<std::string> expected = {
      "velocity: 4 source velocity field(s) NOT baked (bakeVelocity=false); the canonical model has no "
      "per-note velocity (P1/G1), so they are counted and the notes keep the track's current Expression"};
  check(!result.stats.diagnostics.empty(), "bake-off: the report still has lines");
  if (result.stats.diagnostics.size() > 4) {
    check(result.stats.diagnostics[4] == expected[0], "bake-off: the report line says NOT baked");
  } else {
    ++gFailed;
    std::printf("  FAIL: bake-off: the report has no velocity line at index 5\n");
  }
}

// ---- [6] the gap accounting: every counted class named and counted -------------------------------
// One channel states every class the canonical model cannot carry (and only one note pair, so the report stays
// readable): priority via the summary, a bend, the vibrato family, envelope select/release rate, portamento,
// pan weight + layer stereo (G9), random (G10), sequence IO (G11), a filter (G13), a memory write (G7), the
// fade engine (G4b), a reverb preset index (G3b), and the unmapped mute/unknown pair.
MmlSequence buildGapFixture() {
  MmlSequence mml;
  mml.abi = MmlAbiId::Sm64;
  mml.endTick = 48;
  MmlChannel channel;
  channel.index = 0;
  channel.present = true;
  channel.priority = 3;
  channel.program = -1;
  channel.soundfont = 2;
  channel.endTick = 48;
  MmlLayer layer;
  layer.index = 0;
  layer.endTick = 48;
  layer.commands.push_back(layerNote(0, 60, 24, 80));
  layer.commands.push_back(layerNote(24, 65, 24, 80));
  channel.layers.push_back(std::move(layer));
  mml.channels.push_back(std::move(channel));

  placeChannelCommands(
      mml.channels[0], mml.channels[0].layers[0],
      {channelCommand(MmlCommandKind::Bend, 0, {10}),
       channelCommand(MmlCommandKind::VibratoFreq, 0, {20}),
       channelCommand(MmlCommandKind::VibratoDepth, 0, {30}),
       channelCommand(MmlCommandKind::EnvelopeSelect, 0, {1}),
       channelCommand(MmlCommandKind::ReleaseRate, 0, {5}),
       channelCommand(MmlCommandKind::Portamento, 0, {2}),
       channelCommand(MmlCommandKind::PanWeight, 0, {64}),
       channelCommand(MmlCommandKind::Mute, 0, {1}),
       channelCommand(MmlCommandKind::Unknown, 0),
       channelCommand(MmlCommandKind::Random, 0, {0}),
       channelCommand(MmlCommandKind::LoadIo, 0, {3}),
       channelCommand(MmlCommandKind::FilterOn, 0, {0}),
       channelCommand(MmlCommandKind::MemWrite, 0, {0}),
       channelCommand(MmlCommandKind::LayerStereo, 0, {0}),
       channelCommand(MmlCommandKind::VolumeMode, 0, {0}),
       channelCommand(MmlCommandKind::ReverbIndex, 0, {4})});
  return mml;
}

std::vector<std::string> gapReport() {
  return {
      "source: N64 MML (sm64 ABI), sequence-only import: 1 channel(s), 1 layer(s), 18 command(s), end tick 48",
      "bank: EMPTY (sequence-only; the N64 soundfont/transcode step is a later increment) - the model carries "
      "no articulations, so this document has structure but sounds nothing",
      "tracks: Flatten maps each (channel, layer) with notes to its own model track: 1 track(s) from 1 "
      "channel(s)",
      "velocity: 2 source velocity field(s) baked into 0xA8 Expression (round(127 * (v/127)^2) at each note, "
      "emitted on change; the canonical model has no per-note velocity - P1/G1) - 1 0xA8 event(s) emitted",
      "reverb: 1 source reverb preset index site(s) have no model home, and the source states no send this "
      "increment could carry (G3b/P3)",
      "priority: 1 channel(s) state a note priority; carried into the hub priority lane "
      "(notePriority/releasePriority) for the N64 engine's note-pool allocation law (docs/200 §200.17)",
      "pitch offset: 1 bend/bendfine/freqscale command(s) carried as the model's persistent 0xC0 Transpose "
      "+ 0xD8 Tuning registers (the source's channel freqScale register: bend 2^(v/127), bendfine 2^(v/762), "
      "freqscale v/32768; a layer bendfine composes on top; 2 model event(s); the D8 residual grid is 9.375 "
      "cents, worst rounding error 4.7 cents - the G5/P5 fix, 2026-11-10 audit)",
      "vibrato: 2 vibrato command(s) carried as 3 model event(s) (0xB4 Vibrato + 0xB5 VibratoDepth, the "
      "source's own operands) and projected at the N64 law: OoT/MM Audio_GetVibratoFreqScale (64-entry sine, "
      "d = 1 + depth/4096, 2400*log2(1 + byte/512) cents p-p at 179.5 tick-calls/s), SM64 "
      "get_vibrato_freq_scale (folded gVibratoCurve triangle, extent*(2^(p/127)-1), 240 calls/s); readable "
      "and editable in the Vibrato tab; the corpus uses only the default rate 0x800 and the depth byte, the "
      "whole command set (vibfreq/vibdepth/vibdelay/vibreset) is mapped",
      "envelope: 2 envelope-select/release-rate/sustain site(s) deferred to the bank increment: the model's "
      "per-articulation ADSR is chosen from the instrument's envelope script by measured time (docs/167 "
      "§167.5.2) and that script lives in the soundfont (N2; P6/P8/G4b)",
      "portamento: 1 command(s); 0 layer-scope glide(s) carried as per-note 0xC0+0xA4 ramps (the note "
      "sounds from portamentoTargetNote and ramps into its own pitch, seqplayer.c:951-1014; special mode = "
      "delay*time/258 ticks, non-special = ceil(0.744*time) updates at 180 Hz; the ramp is linear where the "
      "engine's is the bend table's convex curve - endpoints exact, shape approximated - the 2026-11-10 "
      "audit's SFX-rate fix)",
      "stereo/headset pan law: 1 `effects`/layer `stereo` site(s); the pan POSITIONS are carried as 0xAA (layer "
      "notepan blended with the channel pan at the sequence's panweight), but the AL stereo/headset gain law "
      "and its strong-side bits have no model home (G9)",
      "random/variation: 1 command(s) dropped; they are runtime properties, not byte functions (G10)",
      "engine IO: 1 sequence IO/message command(s) dropped; they trigger engine-side sound and are not a "
      "music lane (G11)",
      "filters: 1 filter command(s) dropped; the canonical model has no filter object (G13)",
      "self-modifying: 1 memory/table store or dynamic-call command(s) dropped; a statically expanded stream "
      "cannot carry them (G7)",
      "volume fade: 1 volume-mode/relative-volume command(s) folded into the absolute 0xA3 bake (the model's "
      "volume operand has no timer - G4b/P8)",
      "program: 1 channel(s) select an instrument/soundfont; the N64 bank is not built in this increment, so "
      "no 0xA1 ProgramChange is emitted (N2)",
      "not carried (no canonical home): mute x1, unknown command x1",
  };
}

void testGaps() {
  std::printf("[6] the gap accounting: every counted class has its counter and its report line\n");
  const auto imported = importN64SequenceOnly(buildGapFixture(), abiOf(MmlAbiId::Sm64));
  check(imported.ok(), "gaps: import succeeds");
  if (!imported.ok()) return;
  const N64Import& result = imported.value;
  checkEq(result.stats.priorityEvents, 1, "gaps: priorityEvents");
  checkEq(result.stats.pitchBendEvents, 1, "gaps: pitchBendEvents");
  checkEq(result.stats.vibratoEvents, 2, "gaps: vibratoEvents");
  // The vibrato family is CARRIED since docs/200 §200.19: one 0xB4 arm + two 0xB5 depth points.
  checkEq(result.stats.vibratoEventsWritten, 3, "gaps: vibrato model events written (0xB4 + 2 x 0xB5)");
  checkEq(result.stats.adsrEvents, 2, "gaps: adsrEvents (envelope select + release rate)");
  checkEq(result.stats.portamentoEvents, 1, "gaps: portamentoEvents");
  checkEq(result.stats.perNotePanEvents, 1,
          "gaps: perNotePanEvents (layer stereo; the panweight is CARRIED now, not a gap - docs/200 §200.3)");
  checkEq(result.stats.randomEvents, 1, "gaps: randomEvents");
  checkEq(result.stats.engineEvents, 1, "gaps: engineEvents");
  checkEq(result.stats.filterEvents, 1, "gaps: filterEvents");
  checkEq(result.stats.selfModifyingEvents, 1, "gaps: selfModifyingEvents");
  checkEq(result.stats.volumeApproximations, 1, "gaps: volumeApproximations (volume mode)");
  checkEq(result.stats.reverbIndexSites, 1, "gaps: reverbIndexSites (G3b)");
  checkEq(result.stats.unmappedEvents, 2, "gaps: unmappedEvents (mute + unknown)");
  checkEq(result.stats.unknownCommands, 1, "gaps: unknownCommands");
  checkEq(result.stats.programSites, 1, "gaps: programSites (the soundfont summary)");
  checkEq(result.stats.droppedEvents, 7,
          "gaps: droppedEvents totals the dropped classes (the bend site, the panweight AND the priority are "
          "carried now, not dropped)");
  checkEq(result.stats.bendCarryEvents, 2,
          "gaps: the bend carry wrote 0xC0 + 0xD8 (bend 10 -> 12*10/127 = 0.9449 st -> whole 1, raw -1)");
  checkEq(result.stats.velocityBakedNotes, 2, "gaps: velocityBakedNotes");
  checkEq(result.stats.expressionEvents, 1, "gaps: expressionEvents (one change, then the same value)");
  checkEq(result.stats.notes, 2, "gaps: notes still import (a gap is not a failure)");
  checkEq(countOpcode(result.sequence.tracks[0], 0xAA), 0,
          "gaps: a dropped class emits no event (no invented pan)");
  checkEq(result.sequence.reverbType, 0,
          "gaps: a source with no send leaves the header dry (reverbType 0), not an invented preset");
  checkReport(result.stats.diagnostics, gapReport(), "gaps");
}

// ---- [7] layer policy, key suppression, unusable loop window, decode diagnostics -----------------
MmlSequence buildPolicyFixture() {
  MmlSequence mml;
  mml.abi = MmlAbiId::Oot;
  mml.endTick = 48;
  mml.diagnostics.push_back("loop back edge at offset 12 (the walk stopped)");
  MmlChannel channel;
  channel.index = 0;
  channel.present = true;
  channel.endTick = 48;
  MmlLayer first;
  first.index = 0;
  first.endTick = 48;
  first.commands.push_back(layerNote(0, 60, 24, -1));
  first.commands.push_back(layerNote(24, 200, 24, -1));  // final key >= 0x80: the engine mutes it
  MmlLayer second;
  second.index = 1;
  second.endTick = 48;
  second.commands.push_back(layerNote(0, 72, 24, -1));
  second.commands.push_back(layerNote(24, 74, 24, -1));
  channel.layers.push_back(std::move(first));
  channel.layers.push_back(std::move(second));
  mml.channels.push_back(std::move(channel));
  return mml;
}

void testLayerPolicy() {
  std::printf("[7] FirstLayerOnly, key suppression, an unusable loop window, decode diagnostics\n");
  N64ImportOptions options;
  options.layerPolicy = N64ImportOptions::LayerPolicy::FirstLayerOnly;
  options.loopStartTick = 48;
  options.loopEndTick = 24;  // end <= start: the pair must NOT be emitted
  const auto imported = importN64SequenceOnly(buildPolicyFixture(), abiOf(MmlAbiId::Oot), options);
  check(imported.ok(), "policy: import succeeds");
  if (!imported.ok()) return;
  const N64Import& result = imported.value;
  checkEq(result.stats.keptTracks, 1, "policy: one track kept");
  checkEq(result.stats.droppedTracks, 1, "policy: the other layer is dropped");
  checkEq(result.stats.droppedLayerNotes, 2, "policy: its two notes are counted as not carried");
  checkEq(result.stats.notes, 1, "policy: one note imported");
  checkEq(result.stats.suppressedNotes, 1, "policy: the key-200 note is suppressed by format law");
  checkEq(result.stats.loops, 0, "policy: an unusable loop window emits no pair");
  checkEq(countOpcode(result.sequence.tracks[0], 0xC8), 0, "policy: no 0xC8");
  checkEq(countOpcode(result.sequence.tracks[0], 0xCA), 0, "policy: no 0xCA");
  check(result.versionText == "N64 MML (oot ABI)", "policy: versionText names the oot ABI");
  const std::vector<std::string> expected = {
      "source: N64 MML (oot ABI), sequence-only import: 1 channel(s), 2 layer(s), 4 command(s), end tick 48",
      "decode: loop back edge at offset 12 (the walk stopped)",
      "bank: EMPTY (sequence-only; the N64 soundfont/transcode step is a later increment) - the model carries "
      "no articulations, so this document has structure but sounds nothing",
      "tracks: FirstLayerOnly keeps one track per channel: 1 track(s) from 1 channel(s); 1 layer(s) and 2 "
      "note(s) were not carried (G12)",
      "loop: the caller-supplied loop window (start 48, end 24) is not usable (a start >= 0 with end > start "
      "is required); no 0xC8/0xC9/0xCA pair was emitted (G6)",
      "suppressed: 1 note command(s) with a final key outside 0..127; the source engine mutes them by format "
      "law, so nothing is imported and they are only counted (P10)",
  };
  checkReport(result.stats.diagnostics, expected, "policy");
}

// ---- [8] the track ceiling (G12's other half) ---------------------------------------------------
void testTrackCeiling() {
  std::printf("[8] maxModelTracks: the overflow is counted, not silently dropped\n");
  N64ImportOptions options = songOptions();
  options.maxModelTracks = 1;
  const auto imported = importN64SequenceOnly(buildSong(), abiOf(MmlAbiId::Sm64), options);
  check(imported.ok(), "ceiling: import succeeds");
  if (!imported.ok()) return;
  const N64Import& result = imported.value;
  checkEq(static_cast<long long>(result.sequence.tracks.size()), 1, "ceiling: one track kept");
  checkEq(result.stats.keptTracks, 1, "ceiling: keptTracks");
  checkEq(result.stats.droppedTracks, 1, "ceiling: droppedTracks");
  checkEq(result.stats.droppedLayerNotes, 2, "ceiling: the dropped layer's notes are counted");
  checkEq(result.stats.notes, 3, "ceiling: only the kept channel's notes are in the model");
  checkEq(result.stats.sourceNotes, 5, "ceiling: sourceNotes still counts every source note");
  checkEq(result.stats.volumeEvents, 2, "ceiling: a dropped track's channel controls are not counted");
  checkEq(result.stats.loops, 1, "ceiling: the loop pair follows the kept track count");
  const std::vector<std::string> expected = {
      "source: N64 MML (sm64 ABI), sequence-only import: 2 channel(s), 2 layer(s), 10 command(s), end tick 72",
      "bank: EMPTY (sequence-only; the N64 soundfont/transcode step is a later increment) - the model carries "
      "no articulations, so this document has structure but sounds nothing",
      "tracks: Flatten maps each (channel, layer) with notes to its own model track: 1 track(s) from 2 "
      "channel(s); 1 layer(s) and 2 note(s) were not carried (G12)",
      "tempo: 2 0xE8 period event(s) from the source's BPM map (operand = round(BPM * 214.998204), the FF7 "
      "driver's own divisor; both grids are 48 ticks/beat, so no rescale)",
      "velocity: 3 source velocity field(s) baked into 0xA8 Expression (round(127 * (v/127)^2) at each note, "
      "emitted on change; the canonical model has no per-note velocity - P1/G1) - 3 0xA8 event(s) emitted",
      "effects carried: volume 2 (0xA3, master volume and UQ4.4 gain folded), pan 1 (0xAA), reverb send 2 "
      "(0xC2/0xC3/0xEA), legato 1 (0xD0/0xD1)",
      "reverb: the source's per-channel send is carried; the N64 AL aux-bus algorithm and curve are not the "
      "PS1 preset network, so the character is the target's preset (G3/P3); the sequence header names preset 4 "
      "so the send can sound, and the user can change it in DSP Reverb",
      "priority: 1 channel(s) state a note priority; carried into the hub priority lane "
      "(notePriority/releasePriority) for the N64 engine's note-pool allocation law (docs/200 §200.17)",
      "program: 1 channel(s) select an instrument/soundfont; the N64 bank is not built in this increment, so "
      "no 0xA1 ProgramChange is emitted (N2)",
      "loop: the caller-supplied song-level loop at ticks 24..72 is written as a 0xC8 LoopStart plus 0xCA "
      "LoopAgain pair on all 1 track(s); the model loops per track and the source's per-channel loops are not "
      "reconstructed here (G6)",
  };
  checkReport(result.stats.diagnostics, expected, "ceiling");
}

// ---- [9] the tie ladder: a gate longer than the longest note byte ---------------------------------
MmlSequence buildLongGateFixture() {
  MmlSequence mml;
  mml.abi = MmlAbiId::Sm64;
  mml.endTick = 300;
  MmlChannel channel;
  channel.index = 0;
  channel.present = true;
  channel.endTick = 300;
  MmlLayer layer;
  layer.index = 0;
  layer.endTick = 300;
  layer.commands.push_back(layerNote(0, 60, 300, -1));  // 300 = 192 + 96 + 12 ticks of sounding span
  channel.layers.push_back(std::move(layer));
  mml.channels.push_back(std::move(channel));
  return mml;
}

void testTieLadder() {
  std::printf("[9] a 300-tick gate becomes a note plus the Tie ladder\n");
  const auto imported = importN64SequenceOnly(buildLongGateFixture(), abiOf(MmlAbiId::Sm64));
  check(imported.ok(), "ties: import succeeds");
  if (!imported.ok()) return;
  const N64Import& result = imported.value;
  const Track& track = result.sequence.tracks[0];
  checkEq(result.stats.notes, 1, "ties: one note event");
  checkEq(result.stats.ties, 2, "ties: two tie events");
  checkNoteSpans(track, {{0, 60, 192}}, "ties: the note carries the longest ladder span");
  const auto ties = eventsWithOpcode(track, 0x85);
  checkEq(static_cast<long long>(ties.size()), 1, "ties: 0x85 (96 ticks) first");
  const auto lastTie = eventsWithOpcode(track, 0x88);
  checkEq(static_cast<long long>(lastTie.size()), 1, "ties: 0x88 (12 ticks) last");
  if (!ties.empty()) {
    checkEq(ties[0]->tick, 192, "ties: the 96-tick tie starts after the note");
    checkEq(ties[0]->duration, 96, "ties: the first tie's duration");
    check(ties[0]->category == Category::Tie, "ties: category is Tie");
  }
  if (!lastTie.empty()) {
    checkEq(lastTie[0]->tick, 288, "ties: the 12-tick tie closes the 300-tick span");
    checkEq(lastTie[0]->duration, 12, "ties: the last tie's duration");
  }
  const std::vector<std::string> expected = {
      "source: N64 MML (sm64 ABI), sequence-only import: 1 channel(s), 1 layer(s), 1 command(s), end tick 300",
      "bank: EMPTY (sequence-only; the N64 soundfont/transcode step is a later increment) - the model carries "
      "no articulations, so this document has structure but sounds nothing",
      "tracks: Flatten maps each (channel, layer) with notes to its own model track: 1 track(s) from 1 "
      "channel(s)",
  };
  checkReport(result.stats.diagnostics, expected, "ties");
}

// ---- [1] refusals --------------------------------------------------------------------------------
void testRefusals() {
  std::printf("[1] refusals: a mismatched or unknown ABI is a named error, never a guess\n");
  MmlSequence mml;
  mml.abi = MmlAbiId::Oot;
  const auto mismatched = importN64SequenceOnly(mml, abiOf(MmlAbiId::Sm64));
  check(!mismatched.ok(), "refusal: an OoT decode with the SM64 table is refused");
  check(mismatched.error.code == Code::UnsupportedValue, "refusal: the code is UnsupportedValue");
  check(mismatched.error.detail.find("oot ABI") != std::string::npos &&
            mismatched.error.detail.find("sm64 ABI") != std::string::npos,
        "refusal: the detail names both ABIs");
  const auto unknownDecode = importN64SequenceOnly(mml, abiOf(MmlAbiId::Unknown));
  check(!unknownDecode.ok(), "refusal: an Unknown ABI table is refused");
  check(unknownDecode.error.code == Code::UnsupportedValue, "refusal: the code is UnsupportedValue");
  check(unknownDecode.error.detail.find("Unknown") != std::string::npos,
        "refusal: the detail names the undefined ABI");

  // An UNKNOWN decode ABI is allowed (the caller may not know it) - only a CONFLICTING known ABI is refused.
  MmlSequence neutral;
  neutral.abi = MmlAbiId::Unknown;
  const auto accepted = importN64SequenceOnly(neutral, abiOf(MmlAbiId::Mm));
  check(accepted.ok(), "refusal: an Unknown decode ABI is accepted when a table is supplied");
  if (accepted.ok()) {
    check(accepted.value.versionText == "N64 MML (mm ABI)", "refusal: the supplied table names the version");
    check(accepted.value.sequence.tracks.empty(), "refusal: an empty sequence imports an empty model");
    check(accepted.value.stats.diagnostics.size() == 3,
          "refusal: the empty model's report is source + bank + tracks");
  }
}

// =================================================================================================
// [10] N1c - THE FULL SET-IMAGE IMPORT (the N1c hole: the sequence-only mapper was gated, the full-set
// path was not)
// =================================================================================================
//
// WHAT THIS SECTION CATCHES IF IT WERE ABSENT (the header discipline of tests/nds_import.cpp:14-20):
//   [10a] the SM64 full-set path: an import that never builds a bank (`hasBank == false`), a bank built but
//         empty (no articulation / no transcoded sample byte), a program-use resolver that loses the
//         channel's instrument (the program->articulation mapping), or an ordered full-set report that has
//         drifted from n64_import.h's contract. Every count is pinned and printed.
//   [10b] the Zelda64 full set, BOTH shapes: the real OotSoundfont transcode path builds a bank when the
//         sequence names a resolvable use (articulation/sample pins), and a sequence that resolves NO use
//         must degrade by NAME - `hasBank == false`, the exact named degraded report line and the exact
//         `bankLabel` - never a refusal and never silence.
//   [10c] the structural refusals: malformed envelope, no Sequence blob, an out-of-range sequence index, an
//         ABI claim contradicting the descriptor shape, a corrupt AudioTables payload - each with its own
//         base::Code AND a named detail, never just "failed".
//   [10d] the driver route: the `InputBytes{kind = SetImage}` path the GUI uses (inputDriverById("n64")->
//         read) must yield the same track/note/bank counts as the direct `importN64Set(set)`; both printed.
//   [10e] the deliberate breaks: a dropped program mapping and a bank option that makes the bank refuse must
//         fail/behave exactly as the pins say, with both numbers printed (a pin that cannot go red is not a
//         check).
//
// The payload builders are copied BY PATTERN from the sibling synthetic gates (a self-contained test binary
// cannot include another test's translation unit):
//   * the MML stream writer and the opcode-by-mnemonic lookup: tests/n64_seq.cpp;
//   * the `.ctl`/`.tbl` ALSeqFile pair and the VADPCM book/frames: tests/n64_bank.cpp;
//   * the Audiobank soundfont (drum/SFX/instrument pointer lists, the sample header's big-endian
//     codec/medium/size bits, the book's 8-byte zero tail, the 0x30-byte looping AdpcmLoop): tests/
//     n64_soundfont.cpp;
//   * the N64D descriptor payload and the N64S set envelope: tests/n64_set.cpp.

void checkPinned(long long got, long long want, const std::string& what) {
  if (got == want) {
    ++gPassed;
    std::printf("  PASS: %s (asserted %lld)\n", what.c_str(), want);
    return;
  }
  ++gFailed;
  std::printf("  FAIL: %s: asserted %lld got %lld\n", what.c_str(), want, got);
}

void checkSubstring(const std::string& haystack, const char* needle, const std::string& what) {
  const bool found = haystack.find(needle) != std::string::npos;
  ++(found ? gPassed : gFailed);
  if (found) {
    std::printf("  PASS: %s (names \"%s\")\n", what.c_str(), needle);
    return;
  }
  std::printf("  FAIL: %s: the text does not name \"%s\" (got: %s)\n", what.c_str(), needle,
              haystack.c_str());
}

// A full-set refusal: the exact base::Code plus every named detail substring, never just "failed".
void checkSetRefused(const akseq::base::Result<N64Import>& result, Code expected,
                     std::initializer_list<const char*> needles, const std::string& what) {
  if (result.ok()) {
    ++gFailed;
    std::printf("  FAIL: %s: expected the named refusal %s, got a VALUE\n", what.c_str(),
                akseq::base::codeName(expected));
    return;
  }
  if (result.error.code == expected) {
    ++gPassed;
    std::printf("  PASS: %s (refused: %s)\n", what.c_str(), akseq::base::codeName(expected));
  } else {
    ++gFailed;
    std::printf("  FAIL: %s: expected %s got %s (detail: %s)\n", what.c_str(),
                akseq::base::codeName(expected), akseq::base::codeName(result.error.code),
                result.error.detail.c_str());
  }
  for (const char* needle : needles) {
    checkSubstring(result.error.detail, needle, what + " detail");
  }
}

// ---- the byte builders ---------------------------------------------------------------------------

// Big-endian fixed-width writer for the two game-format blob families (.ctl/.tbl and the Audiobank).
struct WireBytes {
  std::vector<std::uint8_t> bytes;
  std::size_t mark() const { return bytes.size(); }
  void u8(std::uint32_t value) { bytes.push_back(static_cast<std::uint8_t>(value & 0xFFu)); }
  void s16(std::int32_t value) {
    const std::uint16_t raw = static_cast<std::uint16_t>(static_cast<std::int16_t>(value));
    u8(raw >> 8);
    u8(raw);
  }
  void u16(std::uint32_t value) {
    u8((value >> 8) & 0xFFu);
    u8(value & 0xFFu);
  }
  void u32(std::uint32_t value) {
    u8((value >> 24) & 0xFFu);
    u8((value >> 16) & 0xFFu);
    u8((value >> 8) & 0xFFu);
    u8(value & 0xFFu);
  }
  void f32(double value) {
    const float f = static_cast<float>(value);
    std::uint32_t raw = 0;
    static_assert(sizeof(raw) == sizeof(f), "32-bit float expected");
    std::memcpy(&raw, &f, sizeof(raw));
    u32(raw);
  }
  void align16() {
    while (bytes.size() % 16u != 0u) bytes.push_back(0u);
  }
  void patchU32(std::size_t at, std::uint32_t value) {
    bytes[at] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    bytes[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    bytes[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    bytes[at + 3] = static_cast<std::uint8_t>(value & 0xFFu);
  }
};

// The MML stream writer: addresses and 16-bit operands are BIG-endian in the source format (tests/n64_seq.cpp
// builds the same way); a `var` operand is the shared <0x80 / 0x80|hi,lo encoding both ABIs use for the
// values this fixture needs.
struct MmlStreamWriter {
  std::vector<std::uint8_t> bytes;
  std::uint32_t mark() const { return static_cast<std::uint32_t>(bytes.size()); }
  void put(std::uint8_t value) { bytes.push_back(value); }
  void put16(std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value >> 8));
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }
  void var(std::uint16_t value) {
    if (value < 0x80u) {
      bytes.push_back(static_cast<std::uint8_t>(value));
      return;
    }
    bytes.push_back(static_cast<std::uint8_t>(0x80u | (value >> 8)));
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }
  void patch16(std::size_t at, std::uint32_t value) {
    bytes[at] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    bytes[at + 1] = static_cast<std::uint8_t>(value & 0xFFu);
  }
};

const MmlAbi& abiTable(MmlAbiId id) { return *akseq::codec::n64::mmlAbi(id); }

// The opcode byte whose row has this mnemonic in this context; a masked family resolves to its base byte (the
// callers OR the inline pitch they want). Mirrors tests/n64_seq.cpp:157.
std::uint8_t opcodeIn(const MmlAbi& table, std::uint8_t section, const char* mnemonic) {
  const std::array<MmlOpRule, 256>& rows = section == kMmlSectionSequence ? table.sequenceRules
                                           : section == kMmlSectionChannel ? table.channelRules
                                                                           : table.layerRules;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const MmlOpRule& row = rows[i];
    if ((row.sections & section) == 0) continue;
    if (std::strcmp(row.mnemonic, mnemonic) != 0) continue;
    if (row.inlineMask != 0 && (i & row.inlineMask) != 0) continue;
    return static_cast<std::uint8_t>(i);
  }
  return 0;
}

// THE SM64 SET'S SEQUENCE: one channel, one layer, one note. `seq_settempo 120`, `seq_initchannels 0x3`,
// `seq_startchannel 0`, then channel 0 selects instrument 0 (the synthetic bank's only instrument), starts
// layer 0 and plays one `notedvg` pitch 60, delay 24, velocity 64, gate 128. Pitch 60 sits in the instrument's
// 40..80 normal zone, so the use resolves to sample B (the looping one).
std::vector<std::uint8_t> buildSm64SetSequence() {
  const MmlAbi& table = abiTable(MmlAbiId::Sm64);
  const std::uint8_t seq = kMmlSectionSequence;
  const std::uint8_t chan = kMmlSectionChannel;
  const std::uint8_t layer = kMmlSectionLayer;
  MmlStreamWriter writer;
  writer.put(opcodeIn(table, seq, "seq_settempo"));
  writer.put(120);
  writer.put(opcodeIn(table, seq, "seq_initchannels"));
  writer.put16(0x0003);
  const std::uint32_t startPatch = writer.mark();
  writer.put(opcodeIn(table, seq, "seq_startchannel"));
  writer.put16(0);
  writer.put(opcodeIn(table, seq, "delay"));
  writer.var(48);
  writer.put(opcodeIn(table, seq, "end"));
  const std::uint32_t channelStart = writer.mark();
  writer.put(opcodeIn(table, chan, "chan_largenoteson"));
  writer.put(opcodeIn(table, chan, "chan_setinstr"));
  writer.put(0x00);  // instrument 0 (the synthetic bank's only real slot)
  const std::uint32_t layerPatch = writer.mark();
  writer.put(opcodeIn(table, chan, "chan_setlayer"));
  writer.put16(0);
  writer.put(opcodeIn(table, chan, "delay"));
  writer.var(48);
  writer.put(opcodeIn(table, chan, "end"));
  const std::uint32_t layerStart = writer.mark();
  writer.put(static_cast<std::uint8_t>(opcodeIn(table, layer, "layer_note0") | 60u));  // pitch 60
  writer.var(24);       // delay
  writer.put(64);       // velocity
  writer.put(128);      // gate (128/256 of the delay => 12 sounding ticks)
  writer.put(opcodeIn(table, layer, "end"));
  writer.patch16(startPatch + 1, channelStart);
  writer.patch16(layerPatch + 1, layerStart);
  return writer.bytes;
}

// A SEQUENCE-SECTION TOP-LEVEL JUMP BACK EDGE is the song's loop. The walker records its tick span on
// `MmlSequence`, and the sequence-only import writes the 0xC8 LoopStart + 0xCA LoopAgain pair without the caller
// supplying loop options. An explicit caller window still wins.
void testSequenceLoopBackEdge() {
  std::printf("[2b] a sequence-section jump back edge becomes the automatic song loop\n");
  const MmlAbi& table = abiTable(MmlAbiId::Sm64);
  const std::uint8_t seq = kMmlSectionSequence;
  const std::uint8_t chan = kMmlSectionChannel;
  const std::uint8_t layer = kMmlSectionLayer;
  MmlStreamWriter writer;
  writer.put(opcodeIn(table, seq, "seq_settempo"));
  writer.put(120);
  writer.put(opcodeIn(table, seq, "seq_initchannels"));
  writer.put16(0x0003);
  const std::uint32_t loopStartOffset = writer.mark();
  writer.put(opcodeIn(table, seq, "seq_startchannel"));
  writer.put16(0);  // patched to the channel script below
  writer.put(opcodeIn(table, seq, "delay"));
  writer.var(48);
  writer.put(opcodeIn(table, seq, "jump"));
  writer.put16(static_cast<std::uint16_t>(loopStartOffset));
  const std::uint32_t channelStart = writer.mark();
  writer.put(opcodeIn(table, chan, "chan_largenoteson"));
  writer.put(opcodeIn(table, chan, "chan_setinstr"));
  writer.put(0x00);
  const std::uint32_t layerPatch = writer.mark();
  writer.put(opcodeIn(table, chan, "chan_setlayer"));
  writer.put16(0);
  writer.put(opcodeIn(table, chan, "delay"));
  writer.var(48);
  writer.put(opcodeIn(table, chan, "end"));
  const std::uint32_t layerStart = writer.mark();
  writer.put(static_cast<std::uint8_t>(opcodeIn(table, layer, "layer_note0") | 60u));
  writer.var(24);
  writer.put(64);
  writer.put(128);
  writer.put(opcodeIn(table, layer, "end"));
  writer.patch16(loopStartOffset + 1, channelStart);
  writer.patch16(layerPatch + 1, layerStart);

  MmlDecodeOptions decodeOptions;
  decodeOptions.length = static_cast<std::uint32_t>(writer.bytes.size());
  MmlDecodeStats stats;
  const auto decoded = decodeMmlSequence(writer.bytes, MmlAbiId::Sm64, decodeOptions, &stats);
  check(decoded.ok(), "loop back edge: the synthetic stream decodes");
  if (!decoded.ok()) return;
  checkEq(decoded.value.loopStartTick, 0, "loop back edge: loopStartTick is the target's tick");
  checkEq(decoded.value.loopEndTick, 48, "loop back edge: loopEndTick is the jump's tick");

  const auto imported = importN64SequenceOnly(decoded.value, abiOf(MmlAbiId::Sm64), N64ImportOptions{});
  check(imported.ok(), "loop back edge: the automatic import succeeds");
  if (!imported.ok()) return;
  const Sequence& sequence = imported.value.sequence;
  checkEq(static_cast<long long>(sequence.tracks.size()), 1, "loop back edge: one track");
  if (sequence.tracks.empty()) return;
  const Track& track = sequence.tracks[0];
  const std::size_t loopStart = indexOfOpcode(track, 0xC8);
  const std::size_t loopEnd = indexOfOpcode(track, 0xCA);
  check(loopStart < track.events.size() && loopEnd < track.events.size(),
        "loop back edge: 0xC8 + 0xCA are emitted without caller loop options");
  if (loopStart < track.events.size()) {
    checkEq(track.events[loopStart].tick, 0, "loop back edge: C8 LoopStart at the target's tick");
  }
  if (loopEnd < track.events.size()) {
    checkEq(track.events[loopEnd].tick, 48, "loop back edge: CA LoopAgain at the jump's tick");
  }
  check(track.loops, "loop back edge: the track's loops flag is set");

  N64ImportOptions explicitOptions;
  explicitOptions.loopStartTick = 12;
  explicitOptions.loopEndTick = 36;
  const auto explicitImport =
      importN64SequenceOnly(decoded.value, abiOf(MmlAbiId::Sm64), explicitOptions);
  check(explicitImport.ok(), "loop back edge: the explicit-window import succeeds");
  if (explicitImport.ok() && !explicitImport.value.sequence.tracks.empty()) {
    const Track& explicitTrack = explicitImport.value.sequence.tracks[0];
    const std::size_t explicitStart = indexOfOpcode(explicitTrack, 0xC8);
    const std::size_t explicitEnd = indexOfOpcode(explicitTrack, 0xCA);
    check(explicitStart < explicitTrack.events.size() && explicitEnd < explicitTrack.events.size(),
          "loop back edge: the explicit window still emits its pair");
    if (explicitStart < explicitTrack.events.size()) {
      checkEq(explicitTrack.events[explicitStart].tick, 12,
              "loop back edge: an explicit caller start wins over the detected one");
    }
    if (explicitEnd < explicitTrack.events.size()) {
      checkEq(explicitTrack.events[explicitEnd].tick, 36,
              "loop back edge: an explicit caller end wins over the detected one");
    }
  }
}

// THE ZELDA64 SET'S SEQUENCE (a minimal but valid OoT `.aseq`): `runseq 0,0`, `tempo 120`, `initchan 0x3`,
// `ldchan 0` -> channel 0, `delay1`, `end`; channel 0 `noshort`, `instr 0` (omitted when `selectInstrument`
// is false, which is the DEGRADED case: a note before any instrument resolves to no program use),
// `ldlayer 0`, `delay 24`, `end`; layer 0 one `notedvg` pitch 60, delay 12, velocity 64, gate 128 (6
// sounding ticks), `end`.
std::vector<std::uint8_t> buildOotSetSequence(bool selectInstrument = true) {
  const MmlAbi& table = abiTable(MmlAbiId::Oot);
  const std::uint8_t seq = kMmlSectionSequence;
  const std::uint8_t chan = kMmlSectionChannel;
  const std::uint8_t layer = kMmlSectionLayer;
  MmlStreamWriter writer;
  writer.put(opcodeIn(table, seq, "runseq"));
  writer.put(0x00);
  writer.put(0x00);
  writer.put(opcodeIn(table, seq, "tempo"));
  writer.put(120);
  writer.put(opcodeIn(table, seq, "initchan"));
  writer.put16(0x0003);
  const std::uint32_t startPatch = writer.mark();
  writer.put(opcodeIn(table, seq, "ldchan"));
  writer.put16(0);
  writer.put(opcodeIn(table, seq, "delay1"));
  writer.put(opcodeIn(table, seq, "end"));
  const std::uint32_t channelStart = writer.mark();
  writer.put(opcodeIn(table, chan, "noshort"));
  if (selectInstrument) {
    writer.put(opcodeIn(table, chan, "instr"));
    writer.put(0x00);  // instrument 0
  }
  const std::uint32_t layerPatch = writer.mark();
  writer.put(opcodeIn(table, chan, "ldlayer"));
  writer.put16(0);
  writer.put(opcodeIn(table, chan, "delay"));
  writer.var(24);
  writer.put(opcodeIn(table, chan, "end"));
  const std::uint32_t layerStart = writer.mark();
  writer.put(static_cast<std::uint8_t>(opcodeIn(table, layer, "notedvg") | 60u));  // pitch 60
  writer.var(12);   // delay
  writer.put(64);   // velocity
  writer.put(128);  // gate (128/256 of the delay => 6 sounding ticks)
  writer.put(opcodeIn(table, layer, "end"));
  writer.patch16(startPatch + 1, channelStart);
  writer.patch16(layerPatch + 1, layerStart);
  return writer.bytes;
}

// ---- the synthetic SM64 `.ctl` / `.tbl` pair (tests/n64_bank.cpp's one-bank fixture, copied by pattern) ----
//
// One bank: a key-split instrument (40..80 normal) over two 2-frame VADPCM samples (A one-shot, B looping),
// one drum, one envelope block. All `.ctl` offsets inside the bank are relative to the bank's 0x10-byte
// header (B = ctlEntry + 0x10); a sample's payload is at `tblEntryOffset + sampleAddr` (docs/165 §10.2/§10.3).

void appendVadpcmFrame(WireBytes& out, std::uint8_t header, std::uint8_t seed) {
  out.u8(header);
  for (int i = 0; i < 8; ++i) {
    const std::uint8_t high = static_cast<std::uint8_t>(((seed + i * 3) & 0x0Fu));
    const std::uint8_t low = static_cast<std::uint8_t>(((seed * 5 + i * 7 + 1) & 0x0Fu));
    out.u8((high << 4) | low);
  }
}

void appendPredictorBook(WireBytes& out) {
  out.u32(2);  // order
  out.u32(1);  // npredictors
  for (int i = 0; i < 16; ++i) out.s16(0);
}

void appendOneShotLoopRecord(WireBytes& out) {
  out.u32(0);  // start
  out.u32(32); // end: 32 playable samples
  out.u32(0);  // count 0 => one-shot
  out.u32(0);  // pad
}

void appendLoopingLoopRecord(WireBytes& out) {
  out.u32(0);           // start
  out.u32(32);          // end
  out.u32(0xFFFFFFFFu);  // count -1 => looping
  out.u32(0);           // pad
  for (int i = 0; i < 16; ++i) out.s16(0);  // the 0x30-byte form: header + predictor state
}

struct Sm64BankFixture {
  std::vector<std::uint8_t> ctl;
  std::vector<std::uint8_t> tbl;
};

Sm64BankFixture makeSm64BankFixture() {
  Sm64BankFixture fixture;
  WireBytes data;  // the bank's control data from B
  data.u32(0);     // B+0  drum pointer-table offset (patched below)
  data.u32(0);     // B+4  instrument pointer table[0] (patched below)
  data.align16();

  // sample A: one-shot, payload at .tbl blob offset 0.
  const std::uint32_t sampleStructA = static_cast<std::uint32_t>(data.mark());
  data.u32(0);  // unused/loaded
  data.u32(0);  // sampleAddr
  const std::size_t loopWordA = data.mark();
  data.u32(0);  // loop offset (patched)
  const std::size_t bookWordA = data.mark();
  data.u32(0);  // book offset (patched)
  data.u32(18);  // two 9-byte VADPCM frames
  data.align16();
  const std::uint32_t bookA = static_cast<std::uint32_t>(data.mark());
  appendPredictorBook(data);
  data.align16();
  const std::uint32_t loopA = static_cast<std::uint32_t>(data.mark());
  appendOneShotLoopRecord(data);
  data.align16();
  data.patchU32(loopWordA, loopA);
  data.patchU32(bookWordA, bookA);

  // sample B: looping, payload at .tbl blob offset 32.
  const std::uint32_t sampleStructB = static_cast<std::uint32_t>(data.mark());
  data.u32(0);
  data.u32(32);  // sampleAddr
  const std::size_t loopWordB = data.mark();
  data.u32(0);
  const std::size_t bookWordB = data.mark();
  data.u32(0);
  data.u32(18);
  data.align16();
  const std::uint32_t bookB = static_cast<std::uint32_t>(data.mark());
  appendPredictorBook(data);
  data.align16();
  const std::uint32_t loopB = static_cast<std::uint32_t>(data.mark());
  appendLoopingLoopRecord(data);
  data.align16();
  data.patchU32(loopWordB, loopB);
  data.patchU32(bookWordB, bookB);

  // one envelope: {2,32700} {1,32700} {1000,16384} HANG (the 1000-tick decay saturates any PSX field, which
  // the pinned transcoded envelope count/report then names).
  const std::uint32_t envelopeOffset = static_cast<std::uint32_t>(data.mark());
  data.s16(2);
  data.s16(32700);
  data.s16(1);
  data.s16(32700);
  data.s16(1000);
  data.s16(16384);
  data.s16(-1);
  data.s16(0);
  data.align16();

  // the key-split instrument: low=A (one-shot), normal=B (loop), high=A.
  const std::uint32_t instrumentOffset = static_cast<std::uint32_t>(data.mark());
  data.u8(0);    // loaded
  data.u8(40);   // normalRangeLo
  data.u8(80);   // normalRangeHi
  data.u8(200);  // releaseRate
  data.u32(envelopeOffset);
  for (const std::uint32_t sample : {sampleStructA, sampleStructB, sampleStructA}) {
    data.u32(sample);
    data.f32(1.0);  // tuning 1.0 => 32000 Hz source rate
  }

  // one drum (sample A, pan 64), then its pointer table.
  const std::uint32_t drumOffset = static_cast<std::uint32_t>(data.mark());
  data.u8(100);  // releaseRate
  data.u8(64);   // pan
  data.u8(0);    // loaded
  data.u8(0);    // pad
  data.u32(sampleStructA);
  data.f32(1.0);
  data.u32(envelopeOffset);
  data.align16();
  const std::uint32_t drumTableOffset = static_cast<std::uint32_t>(data.mark());
  data.u32(drumOffset);
  data.align16();
  data.patchU32(0, drumTableOffset);
  data.patchU32(4, instrumentOffset);

  // assemble the .ctl: 4-byte ALSeqFile header + one 8-byte entry + pad to 16 + the bank header + data.
  WireBytes ctl;
  ctl.u16(1);   // .ctl magic
  ctl.u16(1);   // one bank
  ctl.u32(16);  // entry[0].offset (align16(4 + 8))
  ctl.u32(16 + static_cast<std::uint32_t>(data.bytes.size()));  // entry[0].len
  ctl.align16();
  ctl.u32(1);             // numInstruments
  ctl.u32(1);             // numDrums
  ctl.u32(0);             // sharedSampleBankFlag
  ctl.u32(0x19960214u);   // BCD date
  ctl.bytes.insert(ctl.bytes.end(), data.bytes.begin(), data.bytes.end());
  fixture.ctl = ctl.bytes;

  // assemble the .tbl: 4-byte ALSeqFile header + one 8-byte entry + pad to 16 + sample A at 0, sample B at 32.
  WireBytes tbl;
  tbl.u16(2);   // .tbl magic
  tbl.u16(1);   // one bank entry
  tbl.u32(16);  // entry[0].offset
  tbl.u32(50);  // entry[0].len: 18 bytes at 0, 18 bytes at 32
  tbl.align16();
  appendVadpcmFrame(tbl, 0x00, 1);
  appendVadpcmFrame(tbl, 0x10, 2);
  while (tbl.mark() < 16u + 32u) tbl.u8(0);
  appendVadpcmFrame(tbl, 0x00, 3);
  appendVadpcmFrame(tbl, 0x10, 4);
  fixture.tbl = tbl.bytes;
  return fixture;
}

// ---- the synthetic Zelda64 Audiobank / Audiotable (tests/n64_soundfont.cpp's fixture copied by pattern) ----
//
// One 0x1E0-byte soundfont file (docs/166 §7.2): 2 real instrument slots, 3 drum slots with slot 1 a NULL
// pointer, 2 SFX records, 2 distinct 0x10-byte sample headers, one shared book (order 2, 1 predictor, 16
// coefficients, the 8-byte zero tail the parser requires), one shared AdpcmLoop in its 0x30-byte looping form
// (0x10 header + s16 state[16]), and two envelope lists. The sample header's codec/medium/size word is
// big-endian and the medium picks the descriptor's sample-bank-id slot (0 => sampleBankIds[0]).

constexpr std::size_t kSfDrumList = 0x40;
constexpr std::size_t kSfSfxList = 0x50;
constexpr std::size_t kSfInstr0 = 0x70;
constexpr std::size_t kSfInstr1 = 0x90;
constexpr std::size_t kSfDrum0 = 0xB0;
constexpr std::size_t kSfDrum1 = 0xC0;
constexpr std::size_t kSfSampleA = 0xD0;
constexpr std::size_t kSfSampleB = 0xE0;
constexpr std::size_t kSfLoop = 0x100;
constexpr std::size_t kSfEnvelope0 = 0x150;
constexpr std::size_t kSfEnvelope1 = 0x160;
constexpr std::size_t kSfBook = 0x1B0;
constexpr std::size_t kZeldaSoundfontBytes = 0x1E0;
constexpr std::size_t kZeldaSampleBankBytes = 256;  // the Audiotable blob the two sample spans resolve against

void putU16BE(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint16_t value) {
  bytes[at] = static_cast<std::uint8_t>(value >> 8);
  bytes[at + 1] = static_cast<std::uint8_t>(value & 0xFFu);
}

void putU32BE(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  bytes[at] = static_cast<std::uint8_t>(value >> 24);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 16);
  bytes[at + 2] = static_cast<std::uint8_t>(value >> 8);
  bytes[at + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}

void putF32BE(std::vector<std::uint8_t>& bytes, std::size_t at, float value) {
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  putU32BE(bytes, at, bits);
}

void putS16BE(std::vector<std::uint8_t>& bytes, std::size_t at, std::int16_t value) {
  putU16BE(bytes, at, static_cast<std::uint16_t>(value));
}

std::vector<std::uint8_t> makeZeldaSoundfontBlob() {
  std::vector<std::uint8_t> blob(kZeldaSoundfontBytes, 0);
  // file header: u32 drum-pointer-list base, u32 SFX-list base, then the inline instrument pointer array at 8.
  putU32BE(blob, 0, static_cast<std::uint32_t>(kSfDrumList));
  putU32BE(blob, 4, static_cast<std::uint32_t>(kSfSfxList));
  putU32BE(blob, 8, static_cast<std::uint32_t>(kSfInstr0));
  putU32BE(blob, 12, static_cast<std::uint32_t>(kSfInstr1));

  // drum pointer list: 3 slots (12 bytes) + 4 pad bytes to the 16-byte boundary; slot 1 is a NULL pointer.
  putU32BE(blob, kSfDrumList + 0, static_cast<std::uint32_t>(kSfDrum0));
  putU32BE(blob, kSfDrumList + 4, 0);
  putU32BE(blob, kSfDrumList + 8, static_cast<std::uint32_t>(kSfDrum1));

  // SFX list: 2 SoundEffect records = {u32 sample; f32 tuning}.
  putU32BE(blob, kSfSfxList + 0, static_cast<std::uint32_t>(kSfSampleA));
  putF32BE(blob, kSfSfxList + 4, 1.0F);
  putU32BE(blob, kSfSfxList + 8, static_cast<std::uint32_t>(kSfSampleB));
  putF32BE(blob, kSfSfxList + 12, 2.0F);

  // instrument 0: normal 36..96, low=sampleB@1.5, normal=sampleA@1.0, high=none, envelope0, decay 0x11.
  blob[kSfInstr0 + 0] = 0;
  blob[kSfInstr0 + 1] = 36;
  blob[kSfInstr0 + 2] = 96;
  blob[kSfInstr0 + 3] = 0x11;
  putU32BE(blob, kSfInstr0 + 4, static_cast<std::uint32_t>(kSfEnvelope0));
  putU32BE(blob, kSfInstr0 + 8, static_cast<std::uint32_t>(kSfSampleB));
  putF32BE(blob, kSfInstr0 + 12, 1.5F);
  putU32BE(blob, kSfInstr0 + 16, static_cast<std::uint32_t>(kSfSampleA));
  putF32BE(blob, kSfInstr0 + 20, 1.0F);
  putU32BE(blob, kSfInstr0 + 24, 0);
  putF32BE(blob, kSfInstr0 + 28, 0.0F);

  // instrument 1: full range 0..127, normal=sampleA@1.0, default envelope, decay 0x22.
  blob[kSfInstr1 + 0] = 0;
  blob[kSfInstr1 + 1] = 0;
  blob[kSfInstr1 + 2] = 127;
  blob[kSfInstr1 + 3] = 0x22;
  putU32BE(blob, kSfInstr1 + 4, 0);
  putU32BE(blob, kSfInstr1 + 8, 0);
  putF32BE(blob, kSfInstr1 + 12, 0.0F);
  putU32BE(blob, kSfInstr1 + 16, static_cast<std::uint32_t>(kSfSampleA));
  putF32BE(blob, kSfInstr1 + 20, 1.0F);
  putU32BE(blob, kSfInstr1 + 24, 0);
  putF32BE(blob, kSfInstr1 + 28, 0.0F);

  // drum 0 (semitone 0): pan 100, decay 0x33, tuned sampleB@1.0, envelope1.
  blob[kSfDrum0 + 0] = 0x33;
  blob[kSfDrum0 + 1] = 100;
  blob[kSfDrum0 + 2] = 0;
  putU32BE(blob, kSfDrum0 + 4, static_cast<std::uint32_t>(kSfSampleB));
  putF32BE(blob, kSfDrum0 + 8, 1.0F);
  putU32BE(blob, kSfDrum0 + 12, static_cast<std::uint32_t>(kSfEnvelope1));

  // drum 2 (semitone 2; slot 1 is null): pan 20, decay 0x44, no sample, default envelope.
  blob[kSfDrum1 + 0] = 0x44;
  blob[kSfDrum1 + 1] = 20;
  blob[kSfDrum1 + 2] = 0;
  putU32BE(blob, kSfDrum1 + 4, 0);
  putF32BE(blob, kSfDrum1 + 8, 0.0F);
  putU32BE(blob, kSfDrum1 + 12, 0);

  // sample A: codec 0 (ADPCM), medium 0 (bank slot 0), size 0x12 = 2 frames of 9 bytes, at bank offset 0x10.
  // sample B: codec 3 (SMALL_ADPCM), medium 1 (bank slot 1), size 0x0A = 2 frames of 5 bytes, at 0x40.
  const auto putSample = [&blob](std::size_t at, int codec, int medium, std::uint32_t size,
                                 std::uint32_t sampleAddr) {
    const std::uint32_t bits = (static_cast<std::uint32_t>(codec) << 28) |
                               (static_cast<std::uint32_t>(medium) << 26) | size;
    putU32BE(blob, at, bits);
    putU32BE(blob, at + 4, sampleAddr);
    putU32BE(blob, at + 8, static_cast<std::uint32_t>(kSfLoop));
    putU32BE(blob, at + 12, static_cast<std::uint32_t>(kSfBook));
  };
  putSample(kSfSampleA, 0, 0, 0x12, 0x10);
  putSample(kSfSampleB, 3, 1, 0x0A, 0x40);

  // the shared loop: start 0, end 32, count -1 (infinite), 32 total samples (one decoded frame pair), 16
  // predictor-state samples. A 0..32 window is what the PSX loop solver can place on its 28-sample grid
  // inside the rate band (the SM64 fixture's sample B has the same window), so the Zelda64 transcode can
  // BUILD this bank instead of refusing the sample.
  putU32BE(blob, kSfLoop + 0, 0);
  putU32BE(blob, kSfLoop + 4, 32);
  putU32BE(blob, kSfLoop + 8, 0xFFFF'FFFFu);
  putU32BE(blob, kSfLoop + 12, 32);
  for (std::size_t i = 0; i < 16; ++i) {
    putS16BE(blob, kSfLoop + 0x10 + 2 * i, static_cast<std::int16_t>(100 - 7 * static_cast<int>(i)));
  }

  // envelope 0: (1,127), (10,64), hang; envelope 1: (2,100), restart.
  putS16BE(blob, kSfEnvelope0 + 0, 1);
  putS16BE(blob, kSfEnvelope0 + 2, 127);
  putS16BE(blob, kSfEnvelope0 + 4, 10);
  putS16BE(blob, kSfEnvelope0 + 6, 64);
  putS16BE(blob, kSfEnvelope0 + 8, -1);
  putS16BE(blob, kSfEnvelope0 + 10, 0);
  putS16BE(blob, kSfEnvelope1 + 0, 2);
  putS16BE(blob, kSfEnvelope1 + 2, 100);
  putS16BE(blob, kSfEnvelope1 + 4, -3);
  putS16BE(blob, kSfEnvelope1 + 6, 0);

  // the shared book: order 2, 1 predictor, 16 coefficients, then the 8-byte zero tail (already zero).
  putU32BE(blob, kSfBook + 0, 2);
  putU32BE(blob, kSfBook + 4, 1);
  const std::array<std::int16_t, 16> kBookCoefficients = {100, -50, 25, 12, -6, 3, -2, 1,
                                                          7,   -7,  14, -14, 21, -21, 28, -28};
  for (std::size_t i = 0; i < kBookCoefficients.size(); ++i) {
    putS16BE(blob, kSfBook + 8 + 2 * i, kBookCoefficients[i]);
  }
  return blob;
}

// ---- the N64D descriptor payloads and the N64S set images -------------------------------------

N64DescriptorEntry descriptorEntry(std::uint32_t romAddr, std::uint32_t size, std::int8_t medium,
                                   std::int8_t cachePolicy, std::int16_t shortData1,
                                   std::int16_t shortData2, std::int16_t shortData3) {
  N64DescriptorEntry entry;
  entry.romAddr = romAddr;
  entry.size = size;
  entry.medium = medium;
  entry.cachePolicy = cachePolicy;
  entry.shortData1 = shortData1;
  entry.shortData2 = shortData2;
  entry.shortData3 = shortData3;
  return entry;
}

// The SM64 descriptor shape (n64_set.h's Sm64* kinds). The Sm64BankSets aux is the raw gBankSetsData: one
// big-endian u16 record offset per sequence id (here 2), then {u8 count; u8 bankIds[count]} stored in REVERSE
// JSON order (docs/165 §10.7). One sequence, one bank => aux = {00 02} + {01 00}.
std::vector<N64DescriptorTable> sm64DescriptorTables(const std::vector<std::uint8_t>& sequence,
                                                     const Sm64BankFixture& fixture) {
  std::vector<N64DescriptorTable> tables;
  N64DescriptorTable ctlTable;
  ctlTable.kind = N64DescriptorKind::Sm64CtlTable;
  ctlTable.entries.push_back(descriptorEntry(16, static_cast<std::uint32_t>(fixture.ctl.size() - 16), 0, 0,
                                             0, 0, 0));
  tables.push_back(std::move(ctlTable));
  N64DescriptorTable tblTable;
  tblTable.kind = N64DescriptorKind::Sm64TblTable;
  tblTable.entries.push_back(
      descriptorEntry(16, static_cast<std::uint32_t>(fixture.tbl.size() - 16), 0, 0, 0, 0, 0));
  tables.push_back(std::move(tblTable));
  N64DescriptorTable sequenceTable;
  sequenceTable.kind = N64DescriptorKind::Sm64SequenceTable;
  sequenceTable.entries.push_back(
      descriptorEntry(0, static_cast<std::uint32_t>(sequence.size()), 0, 0, 0, 0, 0));
  tables.push_back(std::move(sequenceTable));
  N64DescriptorTable bankSets;
  bankSets.kind = N64DescriptorKind::Sm64BankSets;
  bankSets.aux = {0x00, 0x02, 0x01, 0x00};
  tables.push_back(std::move(bankSets));
  return tables;
}

// The Zelda64 descriptor shape: one soundfont row whose shortData fields carry the counts and the two
// sample-bank ids (normal=0, dd=0), one sequence row, one sample-bank row reachable as id 0, and the flat
// gSequenceFontTable aux (one u16 offset, then {count; ids}) naming font 0.
std::vector<N64DescriptorTable> zeldaDescriptorTables(const std::vector<std::uint8_t>& sequence) {
  std::vector<N64DescriptorTable> tables;
  N64DescriptorTable soundfont;
  soundfont.kind = N64DescriptorKind::SoundfontTable;
  soundfont.entries.push_back(descriptorEntry(0, static_cast<std::uint32_t>(kZeldaSoundfontBytes), 2, 2,
                                              0x0000, static_cast<std::int16_t>((2 << 8) | 3), 2));
  tables.push_back(std::move(soundfont));
  N64DescriptorTable sequenceTable;
  sequenceTable.kind = N64DescriptorKind::SequenceTable;
  sequenceTable.entries.push_back(
      descriptorEntry(0, static_cast<std::uint32_t>(sequence.size()), 2, 2, 0, 0, 0));
  tables.push_back(std::move(sequenceTable));
  N64DescriptorTable sampleBank;
  sampleBank.kind = N64DescriptorKind::SampleBankTable;
  sampleBank.entries.push_back(
      descriptorEntry(0, static_cast<std::uint32_t>(kZeldaSampleBankBytes), 2, 4, 0, 0, 0));
  tables.push_back(std::move(sampleBank));
  N64DescriptorTable fontList;
  fontList.kind = N64DescriptorKind::SequenceFontList;
  fontList.aux = {0x00, 0x02, 0x01, 0x00};
  tables.push_back(std::move(fontList));
  return tables;
}

N64SetInput makeSetInput(N64BlobKind kind, const char* name, const std::vector<std::uint8_t>& bytes) {
  return N64SetInput{kind, name, std::span<const std::uint8_t>(bytes)};
}

template <class T>
akseq::base::Result<T> failFrom(const akseq::base::Error& error) {
  akseq::base::Result<T> result;
  result.error = error;
  return result;
}

// The SM64 full set: descriptor payload + one Sequence blob + the `.ctl` Soundfont + the `.tbl` SampleBank.
// abiHint is left Unknown ON PURPOSE: the import must resolve the ABI from the descriptor tables' SM64 shape.
akseq::base::Result<N64SetImage> buildSm64SyntheticSet() {
  const Sm64BankFixture fixture = makeSm64BankFixture();
  const std::vector<std::uint8_t> sequence = buildSm64SetSequence();
  const auto payload = serializeAudioTables(sm64DescriptorTables(sequence, fixture), MmlAbiId::Unknown);
  if (!payload.ok()) return failFrom<N64SetImage>(payload.error);
  const N64SetInput inputs[] = {
      makeSetInput(N64BlobKind::AudioTables, "tables", payload.value),
      makeSetInput(N64BlobKind::Sequence, "sm64-seq", sequence),
      makeSetInput(N64BlobKind::Soundfont, "sound_data.ctl", fixture.ctl),
      makeSetInput(N64BlobKind::SampleBank, "sound_data.tbl", fixture.tbl),
  };
  return buildSetImage(std::span<const N64SetInput>(inputs), MmlAbiId::Unknown, "SM64 synthetic set",
                       "constructed in-test by tests/n64_import.cpp");
}

// The Zelda64 full set: descriptor payload + one Sequence blob + the Audiobank Soundfont + the Audiotable
// SampleBank. `abiHint` selects the set's own ABI claim (Oot for the real case; Unknown to exercise the
// "Zelda64 shape but states neither Oot nor Mm" refusal). `selectInstrument` false builds the DEGRADED
// sequence (a note before any instrument selection), whose bank path cannot resolve a program use.
akseq::base::Result<N64SetImage> buildZeldaSyntheticSet(MmlAbiId abiHint, bool selectInstrument = true) {
  const std::vector<std::uint8_t> sequence = buildOotSetSequence(selectInstrument);
  const std::vector<std::uint8_t> soundfont = makeZeldaSoundfontBlob();
  const std::vector<std::uint8_t> sampleBank(kZeldaSampleBankBytes, 0);
  const auto payload = serializeAudioTables(zeldaDescriptorTables(sequence), abiHint);
  if (!payload.ok()) return failFrom<N64SetImage>(payload.error);
  const N64SetInput inputs[] = {
      makeSetInput(N64BlobKind::AudioTables, "tables", payload.value),
      makeSetInput(N64BlobKind::Sequence, "oot-seq", sequence),
      makeSetInput(N64BlobKind::Soundfont, "Audiobank", soundfont),
      makeSetInput(N64BlobKind::SampleBank, "Audiotable", sampleBank),
  };
  return buildSetImage(std::span<const N64SetInput>(inputs), abiHint, "OoT synthetic set",
                       "constructed in-test by tests/n64_import.cpp");
}

// DECODE-PROBE a synthetic stream BEFORE an import uses it (the task's own rule: a fixture that the walker
// refuses must fail here, naming the walker's error, not later as a confusing bank-path degradation).
void probeMmlStream(const std::vector<std::uint8_t>& stream, MmlAbiId abi, int expectedCommands,
                    int expectedNotes, const std::string& what) {
  MmlDecodeOptions options;
  options.length = static_cast<std::uint32_t>(stream.size());
  MmlDecodeStats stats;
  const auto decoded = decodeMmlSequence(stream, abi, options, &stats);
  check(decoded.ok(), what + ": the synthetic stream decodes through decodeMmlSequence");
  if (!decoded.ok()) {
    std::printf("    decode error: %s: %s\n", akseq::base::codeName(decoded.error.code),
                decoded.error.detail.c_str());
    return;
  }
  checkPinned(stats.commands, expectedCommands, what + ": walker command count");
  checkPinned(stats.notes, expectedNotes, what + ": walker note count");
  checkPinned(stats.unknownCommands, 0, what + ": walker unknown command count");
}

// ---- [10c] the structural refusals -----------------------------------------------------------------
void testSetRefusals() {
  std::printf("[10c] set refusals: every structural fault keeps its own base::Code and a named detail\n");
  const auto sm64Set = buildSm64SyntheticSet();
  check(sm64Set.ok(), "refusals: the SM64 reference set builds");
  if (!sm64Set.ok()) return;
  const N64SetImage& set = sm64Set.value;

  // 1. the set ENVELOPE: parseSetImage's refusal reaches the caller unchanged (the span overload).
  checkSetRefused(importN64Set(std::span<const std::uint8_t>()), Code::TooSmall,
                  {"envelope was refused", "shorter than the 20-byte header"},
                  "refusals: an empty set-image span");
  {
    std::vector<std::uint8_t> badEnvelope = set.bytes;
    badEnvelope[0] = 'X';
    checkSetRefused(importN64Set(std::span<const std::uint8_t>(badEnvelope)), Code::BadSignature,
                    {"envelope was refused", "N64S"}, "refusals: a corrupted set-image magic");
  }

  // 2. no Sequence blob. The envelope is VALID (the builder accepts a sequence-less image); the import must
  // refuse NoSequence rather than import a set with nothing to import.
  {
    const Sm64BankFixture fixture = makeSm64BankFixture();
    const std::vector<std::uint8_t> sequence = buildSm64SetSequence();
    const auto payload = serializeAudioTables(sm64DescriptorTables(sequence, fixture), MmlAbiId::Unknown);
    check(payload.ok(), "refusals: the no-sequence AudioTables payload serialises");
    if (payload.ok()) {
      const N64SetInput inputs[] = {makeSetInput(N64BlobKind::AudioTables, "tables", payload.value)};
      const auto noSequence = buildSetImage(std::span<const N64SetInput>(inputs), MmlAbiId::Unknown,
                                            "no-sequence set", "constructed in-test");
      check(noSequence.ok(), "refusals: a set without a Sequence blob still builds (valid envelope)");
      if (noSequence.ok()) {
        checkSetRefused(importN64Set(noSequence.value), Code::NoSequence, {"no Sequence blob"},
                        "refusals: a set with no Sequence blob");
      }
    }
  }

  // 3. sequenceIndex outside the set's Sequence blobs (never a silent first-blob fallback).
  {
    N64ImportOptions options;
    options.sequenceIndex = 2;
    checkSetRefused(importN64Set(set, options), Code::UnsupportedValue,
                    {"sequence index 2", "outside the set's 1 Sequence blob(s)"},
                    "refusals: sequenceIndex out of range");
  }

  // 4. options.abi contradicting the descriptor tables' shape.
  {
    N64ImportOptions options;
    options.abi = MmlAbiId::Oot;
    checkSetRefused(importN64Set(set, options), Code::UnsupportedValue,
                    {"oot ABI", "SM64 (.ctl/.tbl) shape", "the claim and the tables must agree"},
                    "refusals: an ABI claim contradicting the descriptor shape");
  }

  // 5. a corrupt AudioTables descriptor payload is the payload parser's named code, wrapped with the context
  // (not flattened to "failed").
  {
    const std::vector<std::uint8_t> sequence = buildSm64SetSequence();
    const std::vector<std::uint8_t> corruptTables = {1, 2, 3, 4};
    const N64SetInput inputs[] = {
        makeSetInput(N64BlobKind::AudioTables, "tables", corruptTables),
        makeSetInput(N64BlobKind::Sequence, "sm64-seq", sequence),
    };
    const auto corruptSet = buildSetImage(std::span<const N64SetInput>(inputs), MmlAbiId::Unknown,
                                          "corrupt-tables set", "constructed in-test");
    check(corruptSet.ok(), "refusals: the corrupt-AudioTables set builds (the fault is in the blob)");
    if (corruptSet.ok()) {
      checkSetRefused(importN64Set(corruptSet.value), Code::TooSmall,
                      {"AudioTables descriptor payload could not be parsed", "16-byte header"},
                      "refusals: a corrupt AudioTables payload");
    }
  }

  // 6. a Zelda64-shaped set that states neither Oot nor Mm: the shape cannot choose between two different
  // opcode tables, so the ABI is refused by name (n64_import.h's ABI DETECTION rule 3).
  {
    const auto zeldaSet = buildZeldaSyntheticSet(MmlAbiId::Unknown);
    check(zeldaSet.ok(), "refusals: the hint-less Zelda64 set builds");
    if (zeldaSet.ok()) {
      checkSetRefused(importN64Set(zeldaSet.value), Code::UnsupportedValue,
                      {"Zelda64 shape", "refused rather than guessed", "N64ImportOptions::abi"},
                      "refusals: a Zelda64-shaped set with no ABI claim");
    }
  }

  // 7. a set that states no ABI at all (no hint, no descriptor payload): the fix is named.
  {
    const std::vector<std::uint8_t> sequence = buildSm64SetSequence();
    const N64SetInput inputs[] = {makeSetInput(N64BlobKind::Sequence, "sm64-seq", sequence)};
    const auto bareSet = buildSetImage(std::span<const N64SetInput>(inputs), MmlAbiId::Unknown,
                                       "no-abi set", "constructed in-test");
    check(bareSet.ok(), "refusals: the descriptor-less set builds");
    if (bareSet.ok()) {
      checkSetRefused(importN64Set(bareSet.value), Code::UnsupportedValue,
                      {"states no ABI", "N64ImportOptions::abi"},
                      "refusals: a set that states no ABI");
    }
  }

  // 8. a set image with no bytes at all (the object path's own guard).
  {
    const N64SetImage empty;
    checkSetRefused(importN64Set(empty), Code::TooSmall, {"carries no bytes"},
                    "refusals: a set image with no bytes");
  }
}

// ---- [10d] the driver route the GUI uses -----------------------------------------------------------
void testSetDriverRoute() {
  std::printf("[10d] the driver route: InputBytes{kind = SetImage} through inputDriverById(\"n64\")->read\n");
  const auto built = buildSm64SyntheticSet();
  check(built.ok(), "driver: the SM64 set builds");
  if (!built.ok()) return;
  const auto direct = importN64Set(built.value);
  check(direct.ok(), "driver: the direct importN64Set(set) succeeds");
  if (!direct.ok()) return;

  akseq::driver::registerBuiltinDrivers();
  const akseq::driver::InputDriver* driver = akseq::driver::inputDriverById("n64");
  check(driver != nullptr, "driver: the n64 input driver is registered");
  if (driver == nullptr) return;
  check(driver->id() == "n64", "driver: its stable id is \"n64\"");
  check(driver->kind() == akseq::driver::InputKind::SetImage,
        "driver: it declares InputKind::SetImage");

  akseq::driver::InputBytes input;
  input.kind = akseq::driver::InputKind::SetImage;
  input.image = std::span<const std::uint8_t>(built.value.bytes);
  check(driver->canRead(input), "driver: canRead accepts the N64S envelope");
  const auto read = driver->read(input, akseq::driver::ImportOptions{});
  check(read.ok(), "driver: read returns the imported song");
  if (!read.ok()) {
    std::printf("    driver error: %s: %s\n", akseq::base::codeName(read.error.code),
                read.error.detail.c_str());
    return;
  }
  check(read.value.sourceDriverId == "n64", "driver: sourceDriverId is n64");

  const long long directTracks = static_cast<long long>(direct.value.sequence.tracks.size());
  const long long driverTracks = static_cast<long long>(read.value.sequence.tracks.size());
  const long long directNotes = static_cast<long long>(direct.value.sequence.noteCount);
  const long long driverNotes = static_cast<long long>(read.value.sequence.noteCount);
  const long long directArts = static_cast<long long>(direct.value.bank.articulations.size());
  const long long driverArts = static_cast<long long>(read.value.bank.articulations.size());
  const long long directBytes = static_cast<long long>(direct.value.bank.samples.size());
  const long long driverBytes = static_cast<long long>(read.value.bank.samples.size());
  std::printf(
      "  driver route counts: tracks %lld (direct %lld); notes %lld (direct %lld); articulations %lld "
      "(direct %lld); sample bytes %lld (direct %lld)\n",
      driverTracks, directTracks, driverNotes, directNotes, driverArts, directArts, driverBytes, directBytes);
  checkPinned(driverTracks, directTracks, "driver: track count equals the direct import");
  checkPinned(driverNotes, directNotes, "driver: note count equals the direct import");
  checkPinned(driverArts, directArts, "driver: bank articulation count equals the direct import");
  checkPinned(driverBytes, directBytes, "driver: bank sample-byte count equals the direct import");
  // The equality must not be trivially 0 == 0: the reference import has a real model and a real bank.
  checkPinned(directTracks, 1, "driver: the reference import has the pinned one track");
  checkPinned(directNotes, 1, "driver: the reference import has the pinned one note");
  checkPinned(directArts, 1, "driver: the reference import has the pinned one articulation");
}

// ---- [10e] the deliberate breaks that make the pins falsifiable ------------------------------------
void testSetDeliberateBreaks() {
  std::printf("[10e] deliberate breaks: the program-mapping and hasBank pins can go red\n");
  const auto built = buildSm64SyntheticSet();
  check(built.ok(), "breaks: the SM64 set builds");
  if (!built.ok()) return;
  const auto good = importN64Set(built.value);
  check(good.ok(), "breaks: the reference import succeeds");
  if (!good.ok()) return;

  // (1) THE PROGRAM MAPPING. A dropped program mapping would leave articulation 0 owning no source use
  // (programArtIds[0] == -1, the N3-era sequence-only shape); the full-set import maps source use 0 ->
  // model program 0. Both numbers are printed, so the pin is falsifiable by name.
  const int mapped = good.value.programArtIds.empty() ? -1 : good.value.programArtIds[0];
  const int dropped = -1;
  std::printf("  deliberate break: program mapping programArtIds[0] = %d (a dropped mapping would be %d)\n",
              mapped, dropped);
  if (mapped == dropped) {
    ++gFailed;
    std::printf("  FAIL: breaks: DELIBERATE BREAK - the program mapping is missing: programArtIds[0] is %d "
                "(a dropped mapping), the pinned mapping is 0\n",
                mapped);
  } else {
    ++gPassed;
    std::printf("  PASS: breaks: DELIBERATE BREAK - a dropped program mapping would leave "
                "programArtIds[0] = %d; the pin is %d\n",
                dropped, mapped);
  }

  // (1b) THE 0xA1 BAKE. The wrong-samples defect this round fixes was the model carrying no ProgramChange at
  // all: every note then played the bank's default articulation. A bake that silently disappears leaves the
  // track with zero 0xA1 events while the bank still has a program map - that contrast is the break.
  {
    const long long programEvents =
        good.value.sequence.tracks.empty()
            ? 0
            : static_cast<long long>(countOpcode(good.value.sequence.tracks[0], 0xA1));
    std::printf("  deliberate break: 0xA1 events %lld vs pinned %lld (a dropped bake would be 0)\n",
                programEvents, static_cast<long long>(good.value.stats.programChanges));
    if (programEvents == 0) {
      ++gFailed;
      std::printf("  FAIL: breaks: DELIBERATE BREAK - the 0xA1 program bake is missing: the full-set model has "
                  "NO ProgramChange, so every note plays the default articulation\n");
    } else {
      ++gPassed;
      std::printf("  PASS: breaks: DELIBERATE BREAK - a dropped 0xA1 bake would leave 0 program events; the "
                  "full-set model carries the pinned events\n");
    }
    checkPinned(programEvents, 1, "breaks: the SM64 full-set fixture bakes exactly one 0xA1");
    checkPinned(good.value.stats.programChanges, 1, "breaks: stats.programChanges counts the baked event");
    checkPinned(good.value.stats.unresolvedProgramNotes, 0, "breaks: no note was left unresolved");
  }

  // (2) A BANK-PATH FAULT must DEGRADE the same set (a value with hasBank == false and a named reason line),
  // never refuse the sequence half and never silently keep a half-built bank. Both counts are printed.
  N64ImportOptions refusing;
  refusing.bank.maxArticulations = 0;
  const auto degraded = importN64Set(built.value, refusing);
  check(degraded.ok(),
        "breaks: a refusing bank option still returns a VALUE (a bank-path fault is not a refusal)");
  if (!degraded.ok()) return;
  std::printf("  deliberate break: hasBank %d vs pinned %d; articulations %lld vs pinned %lld\n",
              static_cast<int>(degraded.value.hasBank), static_cast<int>(good.value.hasBank),
              static_cast<long long>(degraded.value.bank.articulations.size()),
              static_cast<long long>(good.value.bank.articulations.size()));
  check(!degraded.value.hasBank, "breaks: the refusing bank option degrades hasBank to false");
  checkPinned(static_cast<long long>(degraded.value.bank.articulations.size()), 0,
              "breaks: the degraded import carries no articulation");
  checkPinned(static_cast<long long>(good.value.bank.articulations.size()), 1,
              "breaks: the pinned import carries one articulation");
  bool named = false;
  for (const std::string& line : degraded.value.stats.diagnostics) {
    if (line.find("maxArticulations is zero") != std::string::npos) named = true;
  }
  check(named, "breaks: the degraded report names the refusing option (never silent)");
  checkSubstring(degraded.value.bankLabel, "EMPTY", "breaks: the degraded bankLabel says the bank is empty");
}

// ---- [10a] the SM64 full set: the bank is really built, and the ordered report is the contract -------
std::vector<std::string> sm64FullSetReport() {
  return {
      "set: SM64 synthetic set; 4 blob(s): AudioTables x1, Sequence x1, Soundfont x1, SampleBank x1, SfxTable x0, EngineTable x0",
      "abi: sm64 (from the descriptor tables' SM64 shape)",
      "sequence: blob 0 'sm64-seq' (25 byte(s))",
      "decode: 12 command(s), 1 note(s), 0 call expansion(s), 0 loop pass(es), 0 jump(s), 0 unknown command(s), 0 truncated read(s), 0 depth refusal(s)",
      "bank: SM64 .ctl/.tbl: 1 ALSeqFile bank record(s) parsed",
      "bank: program uses: 1 unique use(s) (0 deduped, 0 unresolved operand(s)); gBankSetsData bank set [0]",
      "bank: transcode: 1 of 1 program use(s) resolved to 1 articulation(s) from 1 transcoded sample payload(s) (18 source -> 16 PSX-ADPCM bytes); ARAM fits the ARAM window; worst SNR 19 dB; worst loop/tuning 14 cent",
      "bank: sm64 banks: 1 bank, 1 instrument slot(s) (1 used), 1 drum slot(s), 2 distinct sample record(s), 1 envelope block(s)",
      "bank: .tbl: 1 distinct sample-bank blob(s) shared by 1 bank(s)",
      "bank: bank model: sm64 .ctl/.tbl (1 bank(s), 1 used by the song)",
      "bank: uses: 1 of 1 resolved (banks 1); kinds sample 0, key-split 1, drum 0, synthetic-wave 0",
      "bank: samples: 1 distinct payload(s), 1 looped; 18 source bytes -> 16 encoded bytes",
      "bank: loops: 1 looped use(s): 0 exact at the source rate, 1 placed by the general integer-block rate law (stored rate = 28*sourceRate/divisor, loop length exact to 0 cents), 0 snapped, 0 dropped",
      "bank: stored rates: 1 row(s): 0 == source rate, 0 >= 90 %, 1 < 90 % (0 below 75 %); min 28000 Hz = 88 % of its source",
      "bank: encoder: worst SNR 18.563260 dB; worst tuning residual 14 cents (folded into fineTuneCents); worst loop residual 0 cents (reported only, not folded into pitch)",
      "bank: envelopes: 1 row(s) converted by measured time (1 hang-sustain, 1 saturated); worst segment decay 4.049x wanted (script 4.1708 s vs chosen 1.0298 s)",
      "bank: tuning: statement of convention \u2014 the source's absolute pitch unity is unit 39; the model keeps the source's own key, and each row's unity key folds its STORAGE rate against the Player's 44100 Hz reference (docs/165 \u00a77.1, docs/167 \u00a7167.5.4)",
      "bank: ARAM: 16 + base 8192 = 8208 bytes with no ARAM downshift (the N64 target has no sample-RAM limit: no row is fitted to a 512 KiB window; the exact-grid loop solver's own rate choice still applies)",
      "tracks: Flatten maps each (channel, layer) with notes to its own model track: 1 track(s) from 1 channel(s)",
      "tempo: 1 0xE8 period event(s) from the source's BPM map (operand = round(BPM * 214.998204), the FF7 driver's own divisor; both grids are 48 ticks/beat, so no rescale)",
      "velocity: 1 source velocity field(s) baked into 0xA8 Expression (round(127 * (v/127)^2) at each note, emitted on change; the canonical model has no per-note velocity - P1/G1) - 1 0xA8 event(s) emitted",
      "engine IO: 1 sequence IO/message command(s) dropped; they trigger engine-side sound and are not a music lane (G11)",
      "program: 1 channel(s) select an instrument/soundfont; 1 0xA1 ProgramChange event(s) baked from the resolved uses (docs/167 \u00a7167.5.3); 0 note(s) had no resolved use and keep the track's previous program",
  };
}

void testSetSm64FullSet() {
  std::printf("[10a] SM64 full set: a real transcoded bank, the program mapping, the ordered report\n");
  const std::vector<std::uint8_t> stream = buildSm64SetSequence();
  probeMmlStream(stream, MmlAbiId::Sm64, 12, 1, "sm64-set");
  const auto built = buildSm64SyntheticSet();
  check(built.ok(), "sm64-set: the set image builds");
  if (!built.ok()) return;

  const auto imported = importN64Set(built.value);
  check(imported.ok(), "sm64-set: importN64Set(set) succeeds");
  if (!imported.ok()) {
    std::printf("    import error: %s: %s\n", akseq::base::codeName(imported.error.code),
                imported.error.detail.c_str());
    return;
  }
  const N64Import& result = imported.value;

  // ---- the canonical model half ----
  check(result.sequence.driver == SourceDriver::Akao, "sm64-set: sequence.driver == Akao");
  checkPinned(result.sequence.ppqn, 48, "sm64-set: ppqn");
  checkPinned(static_cast<long long>(result.sequence.tracks.size()), 1, "sm64-set: model track count");
  checkPinned(static_cast<long long>(result.sequence.trackBits), 1, "sm64-set: trackBits");
  checkPinned(static_cast<long long>(result.sequence.noteCount), 1, "sm64-set: sequence.noteCount");
  checkPinned(result.sequence.reverbType, 0, "sm64-set: no send stated => header stays dry");
  check(result.versionText == "N64 MML (sm64 ABI)", "sm64-set: versionText names the ABI");
  check(result.gameName == "SM64 synthetic set", "sm64-set: gameName is the set's own source name");
  check(result.abi == MmlAbiId::Sm64, "sm64-set: result.abi records the resolved ABI");
  checkPinned(result.stats.sourceChannels, 1, "sm64-set: sourceChannels");
  checkPinned(result.stats.sourceLayers, 1, "sm64-set: sourceLayers");
  checkPinned(result.stats.sourceCommands, 12, "sm64-set: sourceCommands");
  checkPinned(result.stats.keptTracks, 1, "sm64-set: keptTracks");
  checkPinned(result.stats.notes, 1, "sm64-set: model notes");
  checkPinned(result.stats.emittedEvents, 7,
              "sm64-set: emitted events (time signature + measure + tempo + 0xA1 + expression + note + End)");
  checkPinned(result.stats.tempoEvents, 1, "sm64-set: tempo events");
  checkPinned(result.stats.velocityBakedNotes, 1, "sm64-set: source velocity fields");
  checkPinned(result.stats.expressionEvents, 1, "sm64-set: baked Expression events");
  checkPinned(result.stats.programSites, 1, "sm64-set: program selection sites");
  checkPinned(result.stats.programChanges, 1, "sm64-set: the 0xA1 program bake emitted one event");
  checkPinned(result.stats.unresolvedProgramNotes, 0, "sm64-set: no note was left without a program");
  checkPinned(result.stats.engineEvents, 1, "sm64-set: engine IO (seq_initchannels) counted");
  checkPinned(result.stats.droppedEvents, 1, "sm64-set: droppedEvents totals the engine-IO class");
  checkPinned(result.stats.loops, 0, "sm64-set: no caller loop => no loop pair");
  checkPinned(result.stats.decode.commands, 12, "sm64-set: walker command census");
  checkPinned(result.stats.decode.notes, 1, "sm64-set: walker note census");
  checkPinned(result.stats.decode.unknownCommands, 0, "sm64-set: walker unknown commands");

  const Track& track = result.sequence.tracks[0];
  checkNoteSpans(track, {{0, 60, 12}}, "sm64-set: the note (gate 128/256 of delay 24 -> 12 ticks)");
  {
    const auto tempo = eventsWithOpcode(track, 0xE8);
    checkPinned(static_cast<long long>(tempo.size()), 1, "sm64-set: one 0xE8 event");
    if (!tempo.empty()) {
      checkPinned(tempo[0]->operand, 25800, "sm64-set: 120 BPM -> 0xE8 operand 25800");
    }
    const auto expression = eventsWithOpcode(track, 0xA8);
    checkPinned(static_cast<long long>(expression.size()), 1, "sm64-set: one baked 0xA8 event");
    if (!expression.empty()) {
      checkPinned(expression[0]->operand, 32, "sm64-set: velocity 64 -> Expression 32");
    }
    checkPinned(static_cast<long long>(track.events.back().opcode), 0xA0, "sm64-set: the track ends on 0xA0");
    checkPinned(track.events.back().tick, 25, "sm64-set: End one tick after the layer's 24-tick end");
  }

  // ---- THE 0xA1 PROGRAM BAKE (the wrong-samples fix): the model must select the bank's program, and the
  // sequence-only path (no bank) must NOT invent one. That contrast is what fails if the bake is dropped.
  {
    const auto program = eventsWithOpcode(track, 0xA1);
    checkPinned(static_cast<long long>(program.size()), 1, "sm64-set: one 0xA1 ProgramChange event");
    if (!program.empty()) {
      checkPinned(program[0]->tick, 0, "sm64-set: the 0xA1 lands on the note's tick");
      checkPinned(program[0]->operand, 0, "sm64-set: the 0xA1 selects the bank's program 0");
      check(program[0]->category == Category::Control, "sm64-set: 0xA1 is Category::Control");
      checkPinned(program[0]->operandBytes, 1, "sm64-set: 0xA1 carries one program byte");
      const int programOperand = program[0]->operand;
      if (programOperand >= 0 && static_cast<std::size_t>(programOperand) < result.bank.programMap.size() &&
          !result.samples.empty()) {
        checkPinned(result.bank.programMap[static_cast<std::size_t>(programOperand)],
                    result.samples[0].modelProgram,
                    "sm64-set: the 0xA1 operand resolves to the use's articulation");
      }
      bool beforeNote = false;
      for (const Event& event : track.events) {
        if (event.tick == program[0]->tick && event.category == Category::Note) {
          beforeNote = program[0]->offset < event.offset;
        }
      }
      check(beforeNote, "sm64-set: the 0xA1 precedes the note it governs at the same tick");
    }
    // NEGATIVE CONTROL: the sequence-only entry point has no bank, so it must carry NO program events.
    MmlDecodeOptions decodeOptions;
    decodeOptions.length = static_cast<std::uint32_t>(stream.size());
    MmlDecodeStats controlStats;
    const auto decoded = decodeMmlSequence(stream, MmlAbiId::Sm64, decodeOptions, &controlStats);
    check(decoded.ok(), "sm64-set: the fixture stream decodes for the sequence-only control");
    if (decoded.ok()) {
      const auto sequenceOnly = importN64SequenceOnly(*decoded, abiOf(MmlAbiId::Sm64));
      check(sequenceOnly.ok(), "sm64-set: the sequence-only control imports");
      if (sequenceOnly.ok() && !sequenceOnly.value.sequence.tracks.empty()) {
        checkPinned(static_cast<long long>(countOpcode(sequenceOnly.value.sequence.tracks[0], 0xA1)), 0,
                    "sm64-set: the sequence-only path emits no 0xA1 (no bank => no invented program)");
      }
    }
  }

  // ---- the BANK half: the transcode actually happened ----
  check(result.hasBank, "sm64-set: hasBank == true (the SM64 bank path is built)");
  check(result.stats.bankBuildAttempted, "sm64-set: the bank phase ran");
  check(result.stats.bankBuilt, "sm64-set: stats.bankBuilt agrees with hasBank");
  checkPinned(result.stats.bankRecords, 1, "sm64-set: .ctl bank records parsed");
  checkPinned(result.stats.bankUses, 1, "sm64-set: unique program uses the sequence needs");
  checkPinned(result.stats.bankUsesResolved, 1, "sm64-set: resolved program uses");
  checkPinned(result.stats.bankUsesUnresolved, 0, "sm64-set: unresolved program uses");
  checkPinned(result.stats.bankArticulations, 1, "sm64-set: transcoded articulations");
  checkPinned(static_cast<long long>(result.bank.articulations.size()), 1,
              "sm64-set: the bank carries one articulation");
  checkPinned(result.stats.bankSamples, 1, "sm64-set: distinct transcoded sample payloads");
  checkPinned(result.stats.bankSourceSampleBytes, 18, "sm64-set: source VADPCM bytes (2 x 9-byte frames)");
  checkPinned(result.stats.bankLoopedSamples, 1, "sm64-set: the looping sample stayed looped");
  checkPinned(result.stats.bankEnvelopeSaturated, 1, "sm64-set: the 1000-tick decay saturated the PSX field");
  check(result.stats.bankFitsAram, "sm64-set: the synthetic bank fits the default ARAM window");
  check(result.stats.bankEncodedSampleBytes > 0, "sm64-set: PSX-ADPCM bytes were encoded");
  checkPinned(result.stats.bankEncodedSampleBytes, 16,
              "sm64-set: encoded PSX-ADPCM bytes (one 16-byte block)");
  checkPinned(static_cast<long long>(result.bank.samples.size()),
              result.stats.bankEncodedSampleBytes,
              "sm64-set: the uploaded sample section is exactly the encoded bytes");
  check(result.bank.samples.size() % 16u == 0u, "sm64-set: the sample section is whole PSX blocks");
  checkPinned(result.stats.bankWorstLoopCents, 14, "sm64-set: worst loop/tuning residual (cents)");
  std::printf("  asserted: sm64 worst SNR %.6f dB (got %.6f dB)\n", 18.563260,
              result.stats.bankWorstSnrDb);
  checkNear(result.stats.bankWorstSnrDb, 18.563260, 5e-7, "sm64-set: worst PSX round-trip SNR (dB)");
  // The built-bank `bankLabel` is NOT asserted here: importN64Set assigns `phase.label` only in its
  // `!hasBank` branch (n64_import.cpp), so a built bank currently returns an empty label and the built
  // bank's identity reaches the caller only through the ordered `bank:` report lines pinned below. Reported
  // as a finding with this round's result; the label contract is pinned for the DEGRADED path in [10b].

  // ---- THE PROGRAM-CHANGE MAPPING: source use -> model program -> articulation ----
  checkPinned(static_cast<long long>(result.samples.size()), 1,
              "sm64-set: one transcoded-sample row per program use");
  if (!result.samples.empty()) {
    checkPinned(result.samples[0].soundfont, 0, "sm64-set: the use resolved to bank 0");
    checkPinned(result.samples[0].program, 0, "sm64-set: the source instrument operand");
    checkPinned(result.samples[0].key, 60, "sm64-set: the real note key the use carried");
    checkPinned(result.samples[0].modelProgram, 0, "sm64-set: the use became model program 0");
    checkPinned(result.samples[0].sourceKind, 2,
                "sm64-set: the use is the key-split instrument's normal zone");
    checkPinned(result.samples[0].sourceBytes, 18, "sm64-set: the use's source payload bytes");
    checkPinned(static_cast<long long>(result.samples[0].encodedBytes), 16,
                "sm64-set: the use's encoded PSX-ADPCM bytes");
    check(result.samples[0].looped, "sm64-set: the use reached the looping sample");
  }
  checkPinned(static_cast<long long>(result.programArtIds.size()),
              static_cast<long long>(result.bank.articulations.size()),
              "sm64-set: programArtIds is parallel to the articulations");
  if (!result.programArtIds.empty()) {
    checkPinned(result.programArtIds[0], 0, "sm64-set: articulation 0 owns source use 0");
  }
  checkPinned(static_cast<long long>(result.bank.programMap.size()), 128,
              "sm64-set: the bank's program map covers every program byte");
  if (!result.bank.programMap.empty()) {
    checkPinned(result.bank.programMap[0], 0, "sm64-set: program 0 selects articulation 0");
  }

  // The ordered full-set report set: a missing/renamed/reordered line fails here by index.
  checkReport(result.stats.diagnostics, sm64FullSetReport(), "sm64-set");
}

// ---- [10b] the Zelda64 full set -------------------------------------------------------------------
//
// TWO shapes, both required by the "degraded by name" contract:
//   * BUILT: the sequence names an instrument use the synthetic soundfont resolves, so the real Zelda64
//     transcode (parseZelda64BankSet -> collectZelda64ProgramUses -> buildN64Bank) builds a bank. Pinning
//     the articulation/sample counts here is what keeps the Zelda bank path from silently regressing to
//     "always empty".
//   * DEGRADED BY NAME: the same set with a sequence that selects NO instrument (a note before any
//     instrument). The bank build is then a VALUE with `hasBank == false` and an EXACT named line - never
//     a refusal and never silence. That is the N1c contract; it is pinned here so the degraded path keeps
//     a gate of its own.
const char* zeldaDegradedNoUsesLine() {
  return "bank: EMPTY (degraded: the Zelda64 bank build refused - the builder returned an empty bank (no "
         "program use resolved to a decodable sample); the sequence's canonical model is complete and imported "
         "- N2b)";
}

std::vector<std::string> zeldaBuiltReport() {
  return {
      "set: OoT synthetic set; 4 blob(s): AudioTables x1, Sequence x1, Soundfont x1, SampleBank x1, SfxTable x0, EngineTable x0",
      "abi: oot (from the set image's hint)",
      "sequence: blob 0 'oot-seq' (27 byte(s))",
      "decode: 13 command(s), 1 note(s), 0 call expansion(s), 0 loop pass(es), 0 jump(s), 0 unknown command(s), 0 truncated read(s), 0 depth refusal(s)",
      "bank: Zelda64 set: 1 soundfont(s) referenced by the sequence's font list; 1 parsed (2 instrument(s), 2 drum(s)); 2 sample payload span(s) resolved, 0 refused; 256 sample-bank byte(s)",
      "bank: sequence table id 0 recovered from the AudioTables descriptor's non-empty rows and their sizes (the set image carries no blob names, so the dense blob index 0 is not used as a table id)",
      "bank: program uses: 1 unique use(s) (0 deduped, 0 unresolved operand(s)); sequence font list [0]",
      "bank: transcode: 1 of 1 program use(s) resolved to 1 articulation(s) from 1 transcoded sample payload(s) (18 source -> 16 PSX-ADPCM bytes); ARAM fits the ARAM window; worst SNR 100 dB; worst loop/tuning 14 cent",
      "bank: zelda64 banks: 1 soundfont row(s) (1 real); sequence 0 font list [0] (reverse operand law)",
      "bank: soundfont records: 2 instrument slot(s)/2 real, 3 drum slot(s)/2 real, 2 sample header(s), 2 font SFX entr(ies)",
      "bank: sample payloads: 2 resolved/2, 28 bytes, 4 VADPCM frame(s), 64 decoded sample(s), 0 ragged tail(s)",
      "bank: envelopes: 2 EnvelopePoint list(s) parsed, 2 record(s) use the engine default envelope (decomp data.c:548-553 [V])",
      "bank: bank model: zelda64 AudioTables/Audiobank/Audiotable (1 font row(s), 1 used by the song)",
      "bank: font list: sequence 0 [0] reverse operand law (docs/166 \u00a77.4)",
      "bank: uses: 1 of 1 resolved; kinds sample 0, key-split 1, drum 0, font-SFX 0, synthetic-wave 0",
      "bank: samples: 1 distinct payload(s), 1 looped; 18 source bytes -> 16 encoded bytes",
      "bank: loops: 1 looped use(s): 0 exact at the source rate, 1 placed by the general integer-block rate law (stored rate = 28*sourceRate/divisor, loop length exact to 0 cents), 0 snapped, 0 dropped",
      "bank: stored rates: 1 row(s): 0 == source rate, 0 >= 90 %, 1 < 90 % (0 below 75 %); min 28000 Hz = 88 % of its source",
      "bank: encoder: worst SNR 100.000000 dB; worst tuning residual 14 cents (folded into fineTuneCents); worst loop residual 0 cents (reported only, not folded into pitch)",
      "bank: envelopes: 1 row(s) converted by measured time (1 hang-sustain, 0 saturated); segment times use the 240 Hz envelope-delay unit derived in n64_bank.cpp",
      "bank: release: 1 distinct adsrDecayIndex row(s) [? docs/166 does not state the rate table; applied the decomp's own law (heap.c:25-56): t = level * scaleInv/60 s]",
      "bank: decay-index 17: 1 use row(s)",
      "bank: tuning: the source's absolute pitch unity is unit 39 (decomp data.c gPitchFrequencies[39]=1.0 x the 32000 Hz resample rate); the model keeps the source's own key and each row's unity key folds its storage rate against the Player's 44100 Hz reference (docs/166 \u00a77.1, docs/167 \u00a7167.5.4)",
      "bank: ARAM: 16 + base 8192 = 8208 bytes with no ARAM downshift (the N64 target has no sample-RAM limit: no row is fitted to a 512 KiB window; the exact-grid loop solver's own rate choice still applies)",
      "tracks: Flatten maps each (channel, layer) with notes to its own model track: 1 track(s) from 1 channel(s)",
      "tempo: 1 0xE8 period event(s) from the source's BPM map (operand = round(BPM * 214.998204), the FF7 driver's own divisor; both grids are 48 ticks/beat, so no rescale)",
      "velocity: 1 source velocity field(s) baked into 0xA8 Expression (round(127 * (v/127)^2) at each note, emitted on change; the canonical model has no per-note velocity - P1/G1) - 1 0xA8 event(s) emitted",
      "engine IO: 2 sequence IO/message command(s) dropped; they trigger engine-side sound and are not a music lane (G11)",
      "program: 1 channel(s) select an instrument/soundfont; 1 0xA1 ProgramChange event(s) baked from the resolved uses (docs/167 \u00a7167.5.3); 0 note(s) had no resolved use and keep the track's previous program",
  };
}

std::vector<std::string> zeldaDegradedNoUsesReport() {
  return {
      "set: OoT synthetic set; 4 blob(s): AudioTables x1, Sequence x1, Soundfont x1, SampleBank x1, "
      "SfxTable x0, EngineTable x0",
      "abi: oot (from the set image's hint)",
      "sequence: blob 0 'oot-seq' (25 byte(s))",
      "decode: 12 command(s), 1 note(s), 0 call expansion(s), 0 loop pass(es), 0 jump(s), 0 unknown "
      "command(s), 0 truncated read(s), 0 depth refusal(s)",
      "bank: Zelda64 set: 1 soundfont(s) referenced by the sequence's font list; 1 parsed (2 instrument(s), "
      "2 drum(s)); 2 sample payload span(s) resolved, 0 refused; 256 sample-bank byte(s)",
      "bank: sequence table id 0 recovered from the AudioTables descriptor's non-empty rows and their sizes "
      "(the set image carries no blob names, so the dense blob index 0 is not used as a table id)",
      "bank: program uses: 0 unique use(s) (0 deduped, 1 unresolved operand(s)); sequence font list [0]",
      "bank: note at track 0 sounds before any instrument was selected",
      zeldaDegradedNoUsesLine(),
      "bank: no (instrument, key) uses were requested; the bank is empty",
      "tracks: Flatten maps each (channel, layer) with notes to its own model track: 1 track(s) from 1 "
      "channel(s)",
      "tempo: 1 0xE8 period event(s) from the source's BPM map (operand = round(BPM * 214.998204), the FF7 "
      "driver's own divisor; both grids are 48 ticks/beat, so no rescale)",
      "velocity: 1 source velocity field(s) baked into 0xA8 Expression (round(127 * (v/127)^2) at each note, "
      "emitted on change; the canonical model has no per-note velocity - P1/G1) - 1 0xA8 event(s) emitted",
      "engine IO: 2 sequence IO/message command(s) dropped; they trigger engine-side sound and are not a "
      "music lane (G11)",
  };
}

void testSetZeldaBuilt() {
  std::printf("[10b] Zelda64 full set: the real OotSoundfont transcode BUILD (not a degraded line)\n");
  const std::vector<std::uint8_t> stream = buildOotSetSequence();
  probeMmlStream(stream, MmlAbiId::Oot, 13, 1, "oot-set");
  const auto built = buildZeldaSyntheticSet(MmlAbiId::Oot);
  check(built.ok(), "oot-set: the set image builds");
  if (!built.ok()) return;

  const auto imported = importN64Set(built.value);
  check(imported.ok(), "oot-set: importN64Set(set) succeeds");
  if (!imported.ok()) {
    std::printf("    import error: %s: %s\n", akseq::base::codeName(imported.error.code),
                imported.error.detail.c_str());
    return;
  }
  const N64Import& result = imported.value;

  // ---- the model ----
  check(result.sequence.driver == SourceDriver::Akao, "oot-set: sequence.driver == Akao");
  checkPinned(static_cast<long long>(result.sequence.tracks.size()), 1, "oot-set: model track count");
  checkPinned(static_cast<long long>(result.sequence.noteCount), 1, "oot-set: model note count");
  checkPinned(result.stats.notes, 1, "oot-set: notes written to the model");
  checkPinned(result.stats.keptTracks, 1, "oot-set: keptTracks");
  checkPinned(result.stats.sourceChannels, 1, "oot-set: sourceChannels");
  checkPinned(result.stats.sourceLayers, 1, "oot-set: sourceLayers");
  checkPinned(result.stats.sourceCommands, 13, "oot-set: sourceCommands");
  checkPinned(result.stats.tempoEvents, 1, "oot-set: tempo events");
  checkPinned(result.stats.velocityBakedNotes, 1, "oot-set: source velocity fields");
  checkPinned(result.stats.expressionEvents, 1, "oot-set: baked Expression events");
  checkPinned(result.stats.programSites, 1, "oot-set: program selection sites");
  checkPinned(result.stats.programChanges, 1, "oot-set: the 0xA1 program bake emitted one event");
  checkPinned(result.stats.unresolvedProgramNotes, 0, "oot-set: no note was left without a program");
  checkPinned(result.stats.engineEvents, 2, "oot-set: engine IO (runseq + initchan) counted");
  checkPinned(result.stats.droppedEvents, 2, "oot-set: droppedEvents totals the engine-IO class");
  checkPinned(result.stats.decode.commands, 13, "oot-set: walker command census");
  checkPinned(result.stats.decode.notes, 1, "oot-set: walker note census");
  checkPinned(result.stats.decode.unknownCommands, 0, "oot-set: walker unknown commands");
  check(result.versionText == "N64 MML (oot ABI)", "oot-set: versionText names the ABI");
  check(result.gameName == "OoT synthetic set", "oot-set: gameName is the set's own source name");
  check(result.abi == MmlAbiId::Oot, "oot-set: result.abi records the resolved ABI");
  checkPinned(result.sequence.reverbType, 0, "oot-set: no send stated => header stays dry");
  const Track& track = result.sequence.tracks[0];
  checkNoteSpans(track, {{0, 60, 6}}, "oot-set: the note (gate 128/256 of delay 12 -> 6 ticks)");
  {
    // THE 0xA1 BAKE on the Zelda64 path (the same hand-off as SM64: use -> modelProgram -> ProgramChange).
    const auto program = eventsWithOpcode(track, 0xA1);
    checkPinned(static_cast<long long>(program.size()), 1, "oot-set: one 0xA1 ProgramChange event");
    if (!program.empty() && !result.samples.empty()) {
      checkPinned(program[0]->operand, 0, "oot-set: the 0xA1 selects the bank's program 0");
      if (static_cast<std::size_t>(program[0]->operand) < result.bank.programMap.size()) {
        checkPinned(result.bank.programMap[static_cast<std::size_t>(program[0]->operand)],
                    result.samples[0].modelProgram,
                    "oot-set: the 0xA1 operand resolves to the use's articulation");
      }
    }
  }
  checkPinned(static_cast<long long>(track.events.back().opcode), 0xA0, "oot-set: the track ends on 0xA0");
  checkPinned(track.events.back().tick, 13, "oot-set: End one tick after the layer's 12-tick end");
  {
    const auto tempo = eventsWithOpcode(track, 0xE8);
    checkPinned(static_cast<long long>(tempo.size()), 1, "oot-set: one 0xE8 event");
    if (!tempo.empty()) checkPinned(tempo[0]->operand, 25800, "oot-set: 120 BPM -> 0xE8 operand 25800");
    const auto expression = eventsWithOpcode(track, 0xA8);
    checkPinned(static_cast<long long>(expression.size()), 1, "oot-set: one baked 0xA8 event");
    if (!expression.empty()) checkPinned(expression[0]->operand, 32, "oot-set: velocity 64 -> Expression 32");
  }

  // ---- the BANK: the Zelda64 path really transcoded ----
  check(result.hasBank, "oot-set: hasBank == true (the Zelda64 bank path built)");
  check(result.stats.bankBuildAttempted, "oot-set: the Zelda64 bank phase ran");
  check(result.stats.bankBuilt, "oot-set: stats.bankBuilt agrees with hasBank");
  checkPinned(result.stats.bankRecords, 1, "oot-set: parsed soundfonts");
  checkPinned(result.stats.zeldaFonts, 1, "oot-set: soundfonts parsed from the sequence's font list");
  checkPinned(result.stats.zeldaSamplesResolved, 2, "oot-set: sample payload spans resolved");
  checkPinned(result.stats.zeldaSamplesRefused, 0, "oot-set: sample payload spans refused");
  checkPinned(result.stats.bankUses, 1, "oot-set: unique program uses the sequence needs");
  checkPinned(result.stats.bankUsesResolved, 1, "oot-set: resolved program uses");
  checkPinned(result.stats.bankUsesUnresolved, 0, "oot-set: unresolved program uses");
  checkPinned(result.stats.bankArticulations, 1, "oot-set: transcoded articulations");
  checkPinned(static_cast<long long>(result.bank.articulations.size()), 1,
              "oot-set: the bank carries one articulation");
  checkPinned(result.stats.bankSamples, 1, "oot-set: distinct transcoded sample payloads");
  checkPinned(result.stats.bankSourceSampleBytes, 18, "oot-set: source VADPCM bytes (2 x 9-byte frames)");
  check(result.stats.bankEncodedSampleBytes > 0, "oot-set: PSX-ADPCM bytes were encoded");
  checkPinned(result.stats.bankEncodedSampleBytes, 16,
              "oot-set: encoded PSX-ADPCM bytes (one 16-byte block)");
  checkPinned(static_cast<long long>(result.bank.samples.size()),
              result.stats.bankEncodedSampleBytes,
              "oot-set: the uploaded sample section is exactly the encoded bytes");
  check(result.bank.samples.size() % 16u == 0u, "oot-set: the sample section is whole PSX blocks");
  check(result.stats.bankFitsAram, "oot-set: the synthetic bank fits the default ARAM window");
  checkPinned(result.stats.bankLoopedSamples, 1, "oot-set: the looping sample stayed looped");
  checkPinned(result.stats.bankEnvelopeSaturated, 0, "oot-set: no envelope field saturated");
  checkPinned(result.stats.bankWorstLoopCents, 14, "oot-set: worst loop/tuning residual (cents)");
  std::printf("  asserted: oot worst SNR %.6f dB (got %.6f dB)\n", 100.0,
              result.stats.bankWorstSnrDb);
  checkNear(result.stats.bankWorstSnrDb, 100.0, 1e-9,
            "oot-set: worst PSX round-trip SNR (dB; the zero book makes the round trip exact)");

  // ---- THE PROGRAM MAPPING: source use -> model program -> articulation ----
  checkPinned(static_cast<long long>(result.samples.size()), 1,
              "oot-set: one transcoded-sample row per program use");
  if (!result.samples.empty()) {
    checkPinned(result.samples[0].soundfont, 0, "oot-set: the use resolved to font 0");
    checkPinned(result.samples[0].program, 0, "oot-set: the source instrument operand");
    checkPinned(result.samples[0].key, 60, "oot-set: the real note key the use carried");
    checkPinned(result.samples[0].modelProgram, 0, "oot-set: the use became model program 0");
    checkPinned(result.samples[0].sourceKind, 2,
                "oot-set: the use is the key-split font instrument's normal zone");
    checkPinned(result.samples[0].sourceBytes, 18, "oot-set: the use's source payload bytes");
    checkPinned(static_cast<long long>(result.samples[0].encodedBytes), 16,
                "oot-set: the use's encoded PSX-ADPCM bytes");
    check(result.samples[0].looped, "oot-set: the use reached the looping sample");
  }
  if (!result.programArtIds.empty()) {
    checkPinned(result.programArtIds[0], 0, "oot-set: articulation 0 owns source use 0");
  }
  if (!result.bank.programMap.empty()) {
    checkPinned(result.bank.programMap[0], 0, "oot-set: program 0 selects articulation 0");
  }

  checkReport(result.stats.diagnostics, zeldaBuiltReport(), "oot-set");
}

void testSetZeldaDegradedNoUses() {
  std::printf("[10b] Zelda64 full set: NO program use => an EXACT named degraded bank line (never a refusal)\n");
  const std::vector<std::uint8_t> stream = buildOotSetSequence(false);
  probeMmlStream(stream, MmlAbiId::Oot, 12, 1, "oot-degraded");
  const auto built = buildZeldaSyntheticSet(MmlAbiId::Oot, false);
  check(built.ok(), "oot-degraded: the set image builds");
  if (!built.ok()) return;

  const auto imported = importN64Set(built.value);
  check(imported.ok(), "oot-degraded: importN64Set(set) returns a VALUE (a bank-path fault is not a refusal)");
  if (!imported.ok()) {
    std::printf("    import error: %s: %s\n", akseq::base::codeName(imported.error.code),
                imported.error.detail.c_str());
    return;
  }
  const N64Import& result = imported.value;

  // ---- the model is REAL: the sequence half imported even though the bank did not ----
  checkPinned(static_cast<long long>(result.sequence.tracks.size()), 1,
              "oot-degraded: model track count");
  checkPinned(static_cast<long long>(result.sequence.noteCount), 1, "oot-degraded: model note count");
  checkPinned(result.stats.notes, 1, "oot-degraded: notes written to the model");
  checkPinned(result.stats.programSites, 0, "oot-degraded: no instrument was selected");
  checkPinned(result.stats.programChanges, 0, "oot-degraded: no 0xA1 program changes (no bank)");
  checkPinned(result.stats.unresolvedProgramNotes, 0, "oot-degraded: no bake ran, so no unresolved tally");
  checkPinned(static_cast<long long>(countOpcode(result.sequence.tracks[0], 0xA1)), 0,
              "oot-degraded: no 0xA1 ProgramChange is invented when the bank is empty");
  checkPinned(result.stats.decode.commands, 12, "oot-degraded: walker command census");
  checkPinned(result.stats.sourceCommands, 12, "oot-degraded: sourceCommands");

  // ---- the bank path resolves NOTHING and says so, by name ----
  check(!result.hasBank, "oot-degraded: hasBank == false");
  check(result.stats.bankBuildAttempted, "oot-degraded: the Zelda64 bank phase ran");
  check(!result.stats.bankBuilt, "oot-degraded: stats.bankBuilt agrees with hasBank == false");
  check(result.bank.articulations.empty() && result.bank.samples.empty(),
        "oot-degraded: the bank is EMPTY (never a half-built bank)");
  checkPinned(result.stats.bankUses, 0, "oot-degraded: unique program uses");
  checkPinned(result.stats.bankArticulations, 0, "oot-degraded: no articulation was built");
  check(result.bankLabel == "N64 Zelda64 bank (EMPTY: the OotSoundfont transcode refused)",
        "oot-degraded: the bankLabel sentence says the bank was not built");
  bool degradedLineFound = false;
  for (const std::string& line : result.stats.diagnostics) {
    if (line == zeldaDegradedNoUsesLine()) degradedLineFound = true;
  }
  check(degradedLineFound, "oot-degraded: the report carries the EXACT named degraded line");
  // Position 8: the contract prefix (set/abi/sequence/decode + the Zelda set line) plus the recovered
  // sequence-table-id line the byte route needs (added 2026-11-12) then the program-use and its diagnostic.
  check(result.stats.diagnostics.size() > 8u && result.stats.diagnostics[8] == zeldaDegradedNoUsesLine(),
        "oot-degraded: the degraded line is the 9th report line, at its contract position");

  checkReport(result.stats.diagnostics, zeldaDegradedNoUsesReport(), "oot-degraded");
}

// ---- [11] the pitch-bend carry --------------------------------------------------------------------
//
// The G5/P5 fix (2026-11-10 audit round). The source's pitch offset is ONE channel register
// (`channel->freqScale`, decomp seqplayer.c:1391/:1398/:1405): `bend` writes 2^(v/127), `bendfine` 2^(v/762),
// `freqscale` v/32768, and the register multiplies every note until the next command replaces it. Layer
// `bendfine` (0xCE) is the same one scope down (`layer->bend`, applied at note time, seqplayer.c:840/:1033)
// and composes multiplicatively - additively in semitones - with the channel register.
//
// The model carries both scopes as the Player's two PERSISTENT absolute pitch registers: 0xC0 Transpose
// (whole semitones) plus 0xD8 Tuning (absolute residual, 9.375-cent grid). 0xA4 slides are the WRONG carrier
// because the Player clears a slide at every note-on, which would drop state the engine keeps.
//
// Hand-computed expectations (offset semitones = 12*log2(multiplier); D8 raw r carries r*12/128 semitones):
//   bend 64            12*64/127 = 6.047244 st -> whole 6, residual 0.047244 st -> raw round(0.5039) = 1
//                      (the discriminator: the wrong 2^(v/128) law lands exactly on 6.0 with residual raw 0)
//   bendfine 127       12*127/762 = 2.0 st EXACTLY -> whole 2, raw 0
//   freqscale 16384    16384/32768 = 0.5 -> -12 st -> whole -12, raw 0
//   bend -127          12*-127/127 = -12 st -> whole -12, raw 0
//   layer bendfine 64  12*64/762 = 1.007879 st over a channel bend of 0 -> merged 1.007879 -> whole 1, raw 0
//   then bend 13       channel 12*13/127 = 1.228346 + layer 1.007879 = 2.236226 -> whole 2, raw round(2.5197) = 3
//   then bend -64      channel 12*-64/127 = -6.047244 + layer 1.007879 = -5.039365 -> whole -5, raw 0
//                      (the layer contribution SURVIVES the later channel bend - the composition pin)
void testBendCarry() {
  std::printf("[11] the pitch-bend carry: 0xC0+0xD8 persistent registers, both scopes, the composition\n");

  // ---- fixture A: channel scope, one command of each spelling ------------------------------------
  MmlSequence mml;
  mml.abi = MmlAbiId::Sm64;
  mml.tempo.push_back(MmlTempo{0, 120});
  mml.endTick = 48;
  MmlChannel channel;
  channel.index = 0;
  channel.present = true;
  channel.priority = 0;
  channel.program = -1;
  channel.soundfont = -1;
  channel.endTick = 48;
  MmlLayer layer;
  layer.index = 0;
  layer.endTick = 48;
  layer.commands.push_back(layerNote(0, 60, 8, 100));
  layer.commands.push_back(layerNote(24, 62, 8, 100));
  channel.layers.push_back(std::move(layer));
  mml.channels.push_back(std::move(channel));
  placeChannelCommands(mml.channels[0], mml.channels[0].layers[0],
                       {channelCommand(MmlCommandKind::Bend, 8, {64}),
                        channelCommand(MmlCommandKind::BendFine, 16, {127}),
                        channelCommand(MmlCommandKind::FreqScale, 32, {(16384 >> 8) & 0xFF, 16384 & 0xFF}),
                        channelCommand(MmlCommandKind::Bend, 40, {129})});  // 129 as int8 is -127

  const auto imported = importN64SequenceOnly(mml, abiOf(MmlAbiId::Sm64));
  check(imported.ok(), "bend: import succeeds");
  if (!imported.ok()) return;
  const N64Import& result = imported.value;
  checkEq(result.stats.pitchBendEvents, 4, "bend: four sites counted");
  check(result.stats.droppedEvents == 0, "bend: carried sites are NOT part of droppedEvents");

  const Track& track = result.sequence.tracks.at(0);
  // Collect the carried registers in tick order.
  std::vector<std::array<int, 3>> carries;  // {tick, 0xC0 operand (signed), 0xD8 raw (signed)}
  int c0Seen = 0;
  int d8Seen = 0;
  for (const Event& event : track.events) {
    if (event.category != Category::Control) continue;
    if (event.opcode == 0xC0) {
      ++c0Seen;
      carries.push_back({static_cast<int>(event.tick),
                         static_cast<std::int8_t>(event.raw[0]), -1000});
    } else if (event.opcode == 0xD8) {
      ++d8Seen;
      carries.push_back({static_cast<int>(event.tick), -1000,
                         static_cast<std::int8_t>(event.raw[0])});
    }
  }
  const auto carryAt = [&carries](int tick) {
    std::array<int, 2> out{0, 0};  // {whole, raw}
    for (const auto& entry : carries) {
      if (entry[0] != tick) continue;
      if (entry[1] != -1000) out[0] = entry[1];
      if (entry[2] != -1000) out[1] = entry[2];
    }
    return out;
  };
  checkEq(static_cast<long long>(c0Seen), 3, "bend: three 0xC0 Transpose events");
  checkEq(static_cast<long long>(d8Seen), 2, "bend: two 0xD8 Tuning events (raw changes only)");

  const auto wholeOf = [](const std::array<int, 2>& c) { return c[0]; };
  const auto rawOf = [](const std::array<int, 2>& c) { return c[1]; };
  checkEq(wholeOf(carryAt(8)), 6, "bend 64: whole part is 6");
  checkEq(rawOf(carryAt(8)), 1, "bend 64: the residual raw is 1 (the 2^(v/127) law, not 2^(v/128))");
  checkEq(wholeOf(carryAt(16)), 2, "bendfine 127: whole part is 2 (12*127/762 is exact)");
  checkEq(rawOf(carryAt(16)), 0, "bendfine 127: residual is zero");
  checkEq(wholeOf(carryAt(32)), -12, "freqscale 16384: whole part is -12 (half rate)");
  // bend -127 at tick 40 wants -12 st again: the registers ALREADY hold -12 from the freqscale, so the
  // carry correctly writes nothing new - no event exists at tick 40 and the state stays at tick 32's -12.
  bool wroteAt40 = false;
  for (const auto& entry : carries) {
    if (entry[0] == 40) wroteAt40 = true;
  }
  check(!wroteAt40, "bend -127 after -12: a redundant state write is correctly skipped (no event at 40)");
  checkEq(result.stats.bendCarryEvents, 5, "bend: five model events written (the last bend is a no-op)");
  checkEq(result.stats.bendClampEvents, 0, "bend: nothing clamped in this fixture");

  // THE CARRY IS THE SOURCE'S OFFSET, within the named D8 grid (half a step = 4.69 cents).
  const auto carriedSt = [](const std::array<int, 2>& c) {
    return static_cast<double>(c[0]) + static_cast<double>(c[1]) * 12.0 / 128.0;
  };
  checkNear(carriedSt(carryAt(8)), 12.0 * 64.0 / 127.0, 0.047, "bend 64: carried offset within half a D8 step");
  checkNear(carriedSt(carryAt(16)), 12.0 * 127.0 / 762.0, 1e-9, "bendfine 127: carried offset exact");
  checkNear(carriedSt(carryAt(32)), -12.0, 1e-9, "freqscale 16384: carried offset exact");

  // ---- fixture B: the layer composition -----------------------------------------------------------
  MmlSequence mmlB;
  mmlB.abi = MmlAbiId::Oot;
  mmlB.tempo.push_back(MmlTempo{0, 120});
  mmlB.endTick = 48;
  MmlChannel channelB;
  channelB.index = 0;
  channelB.present = true;
  channelB.priority = 0;
  channelB.program = -1;
  channelB.soundfont = -1;
  channelB.endTick = 48;
  MmlLayer layerB0;
  layerB0.index = 0;
  layerB0.endTick = 48;
  layerB0.commands.push_back(layerNote(0, 60, 8, 100));
  channelB.layers.push_back(std::move(layerB0));
  MmlLayer layerB1;
  layerB1.index = 1;
  layerB1.endTick = 48;
  layerB1.commands.push_back(layerNote(0, 67, 8, 100));
  channelB.layers.push_back(std::move(layerB1));
  mmlB.channels.push_back(std::move(channelB));
  placeChannelCommands(mmlB.channels[0], mmlB.channels[0].layers[0],
                       {channelCommand(MmlCommandKind::Bend, 5, {0}),
                        channelCommand(MmlCommandKind::Bend, 20, {13}),
                        channelCommand(MmlCommandKind::Bend, 26, {192})});  // 192 as int8 is -64
  // Layer 1's bendfine (the OoT layer 0xCE): it must land on ITS OWN track only, composed with the channel.
  mmlB.channels[0].layers[1].commands.push_back(
      commandOf(MmlCommandKind::BendFine, 10, kMmlSectionLayer, {64}));

  const auto importedB = importN64SequenceOnly(mmlB, abiOf(MmlAbiId::Oot));
  check(importedB.ok(), "bend-layer: import succeeds");
  if (!importedB.ok()) return;
  const N64Import& resultB = importedB.value;
  checkEq(static_cast<long long>(resultB.sequence.tracks.size()), 2, "bend-layer: two model tracks");
  checkEq(resultB.stats.pitchBendEvents, 4, "bend-layer: four sites (three channel + one layer)");
  // Track 0 (layer 0): channel bends only. Ticks 5/20/26 with v 0/13/-64.
  const Track& track0 = resultB.sequence.tracks.at(0);
  int track0C0 = 0;
  std::vector<std::pair<int, int>> track0Carries;
  for (const Event& event : track0.events) {
    if (event.category == Category::Control && event.opcode == 0xC0) {
      ++track0C0;
      track0Carries.emplace_back(static_cast<int>(event.tick), static_cast<std::int8_t>(event.raw[0]));
    }
  }
  checkEq(static_cast<long long>(track0C0), 2, "bend-layer: track 0 carries two channel 0xC0 events");
  // The bend 0 at tick 5 states the centre with nothing in force: no register is written. Track 0 is
  // LAYER 0, so its carries are the CHANNEL register only (the layer bendfine lives on track 1).
  bool wroteC0At5 = false;
  for (const auto& entry : track0Carries) {
    if (entry.first == 5) wroteC0At5 = true;
  }
  check(!wroteC0At5, "bend-layer: bend 0 with nothing in force writes no register");
  checkEq(track0Carries[0].first, 20, "bend-layer: track 0's first carry is the tick-20 bend");
  checkEq(track0Carries[0].second, 1, "bend 13: whole 1");
  checkEq(track0Carries[1].second, -6,
          "bend -64 on track 0: whole -6 (channel only: 12*-64/127 = -6.047)");
  // The channel-only residual at tick 20: 1.228346 - 1 = 0.228346 st -> raw round(2.4357) = 2.
  int track0RawAt20 = 0;
  bool sawTrack0Raw = false;
  for (const Event& event : track0.events) {
    if (event.category == Category::Control && event.opcode == 0xD8 && event.tick == 20) {
      track0RawAt20 = static_cast<std::int8_t>(event.raw[0]);
      sawTrack0Raw = true;
    }
  }
  check(sawTrack0Raw, "bend-layer: track 0 writes a 0xD8 at tick 20");
  checkEq(track0RawAt20, 2, "bend-layer: track 0 residual raw 2 (channel law only)");
  // Track 1 (layer 1): the layer's bendfine composes with EVERY channel state that follows it.
  const Track& track1 = resultB.sequence.tracks.at(1);
  std::vector<std::pair<int, int>> track1Carries;
  for (const Event& event : track1.events) {
    if (event.category == Category::Control && event.opcode == 0xC0) {
      track1Carries.emplace_back(static_cast<int>(event.tick), static_cast<std::int8_t>(event.raw[0]));
    }
  }
  checkEq(static_cast<long long>(track1Carries.size()), 3, "bend-layer: track 1 carries three 0xC0 events");
  checkEq(track1Carries[0].first, 10, "bend-layer: the layer's own carry lands at ITS tick 10");
  checkEq(track1Carries[0].second, 1, "bend-layer: layer bendfine 64 = whole 1 over channel 0");
  checkEq(track1Carries[1].second, 2, "bend-layer: channel bend 13 composes: 1.228 + 1.008 -> whole 2");
  checkEq(track1Carries[2].second, -5,
          "bend-layer: the LAYER CONTRIBUTION SURVIVES the later channel bend (-6.05 + 1.01 -> whole -5)");
  // The residual on track 1 at tick 20 is the composition discriminator: raw 3.
  int track1RawAt20 = 0;
  bool sawRawAt20 = false;
  for (const Event& event : track1.events) {
    if (event.category == Category::Control && event.opcode == 0xD8 && event.tick == 20) {
      track1RawAt20 = static_cast<std::int8_t>(event.raw[0]);
      sawRawAt20 = true;
    }
  }
  check(sawRawAt20, "bend-layer: track 1 writes a 0xD8 at tick 20");
  checkEq(track1RawAt20, 3, "bend-layer: composed residual raw 3 (2.236 st -> 2 + 3*12/128)");

  // ---- fixture C: the layer portamento glide-in ---------------------------------------------------
  // OoT layer 0xC7, special mode 1 (0x81), target 67, time 255; note 60 gate 56. The engine sounds the
  // note at portamentoTargetNote 67 (delta +7) and ramps into 60 over delay*time*0x7F00/0x800000 =
  // 56*255*32512/8388608 = 55.3 -> 55 ticks. The model: 0xC0 {7} + 0xA4 {55, -7} at the note tick, and the
  // glide's restore 0xC0 {0} when the offset ends.
  MmlSequence mmlC;
  mmlC.abi = MmlAbiId::Oot;
  mmlC.tempo.push_back(MmlTempo{0, 120});
  mmlC.endTick = 96;
  MmlChannel channelC;
  channelC.index = 0;
  channelC.present = true;
  channelC.priority = 0;
  channelC.program = -1;
  channelC.soundfont = -1;
  channelC.endTick = 96;
  MmlLayer layerC;
  layerC.index = 0;
  layerC.endTick = 96;
  MmlCommand arm = commandOf(MmlCommandKind::Portamento, 0, kMmlSectionLayer, {0x81, 67});
  arm.value = 255;  // the special variant's u8 time, decoded into `value`
  layerC.commands.push_back(arm);
  MmlCommand glideNote = layerNote(4, 60, 56, 100);
  glideNote.value = 56;  // the note's own delay (the engine's layer->delay)
  layerC.commands.push_back(glideNote);
  channelC.layers.push_back(std::move(layerC));
  mmlC.channels.push_back(std::move(channelC));

  const auto importedC = importN64SequenceOnly(mmlC, abiOf(MmlAbiId::Oot));
  check(importedC.ok(), "bend-glide: import succeeds");
  if (!importedC.ok()) return;
  const N64Import& resultC = importedC.value;
  checkEq(resultC.stats.portamentoEvents, 1, "bend-glide: the arm is counted");
  checkEq(resultC.stats.portamentoGlides, 1, "bend-glide: the glide is carried");
  const Track& trackC = resultC.sequence.tracks.at(0);
  int c0At4 = -1;
  int a4Length = -1;
  int a4Delta = -1;
  int c0RestoreTick = -1;
  int c0RestoreValue = -1;
  for (const Event& event : trackC.events) {
    if (event.category != Category::Control) continue;
    if (event.opcode == 0xC0 && event.tick == 4 && c0At4 < 0) {
      c0At4 = static_cast<std::int8_t>(event.raw[0]);
    } else if (event.opcode == 0xA4 && a4Length < 0) {
      a4Length = event.raw[0];
      a4Delta = static_cast<std::int8_t>(event.raw[1]);
    } else if (event.opcode == 0xC0 && event.tick > 4 && c0RestoreTick < 0) {
      c0RestoreTick = static_cast<int>(event.tick);
      c0RestoreValue = static_cast<std::int8_t>(event.raw[0]);
    }
  }
  checkEq(c0At4, 7, "bend-glide: the note sounds from +7 (0xC0 {7} at the note tick)");
  checkEq(a4Length, 55, "bend-glide: the glide length is the decomp law's 55 ticks (56*255/258)");
  checkEq(a4Delta, -7, "bend-glide: the ramp carries the note back home (-7)");
  checkEq(c0RestoreTick, 59, "bend-glide: the offset ends at tick 4 + 55 = 59");
  checkEq(c0RestoreValue, 0, "bend-glide: the restore writes the written pitch (0xC0 {0})");
}

// ---- [11e] the VolumeScale fold (the round-2 audit's volume fix) -----------------------------------
//
// The engine's channel volume is THREE multiplicands: volume * volumeScale * fadeVolume
// (seqplayer.c:1385 in OoT, the same /128 law in SM64). VolumeScale (0xE0 volexp/setvolscale) was
// COUNTED-ONLY before, so every passage under a volexp played at the wrong level - the user's "volumes
// far too sensitive". The fold now carries it exactly: an absolute-replace state that emits 0xA3 on
// change, like a setvol.
void testVolumeScaleFold() {
  std::printf("[11e] the VolumeScale fold: the engine\'s third volume multiplicand\n");
  MmlSequence mml;
  mml.abi = MmlAbiId::Oot;
  mml.tempo.push_back(MmlTempo{0, 120});
  mml.endTick = 48;
  MmlChannel channel;
  channel.index = 0;
  channel.present = true;
  channel.priority = 0;
  channel.program = -1;
  channel.soundfont = -1;
  channel.endTick = 48;
  MmlLayer layer;
  layer.index = 0;
  layer.endTick = 48;
  layer.commands.push_back(layerNote(0, 60, 8, 100));
  channel.layers.push_back(std::move(layer));
  mml.channels.push_back(std::move(channel));
  placeChannelCommands(mml.channels[0], mml.channels[0].layers[0],
                       {channelCommand(MmlCommandKind::VolumeScale, 8, {64}),   // 64/128 = half
                        channelCommand(MmlCommandKind::Volume, 16, {100}),
                        channelCommand(MmlCommandKind::VolumeScale, 24, {128})});  // back to unity

  const auto imported = importN64SequenceOnly(mml, abiOf(MmlAbiId::Oot));
  check(imported.ok(), "volscale: import succeeds");
  if (!imported.ok()) return;
  const N64Import& result = imported.value;
  checkEq(result.stats.volumeScaleEvents, 2, "volscale: two 0xE0 sites applied");
  checkEq(result.stats.volumeApproximations, 0, "volscale: no longer counted as an approximation");
  std::vector<std::pair<int, int>> volumes;  // tick, 0xA3 operand
  for (const Event& event : result.sequence.tracks.at(0).events) {
    if (event.category == Category::Control && event.opcode == 0xA3) {
      volumes.emplace_back(static_cast<int>(event.tick), event.operand & 0xFF);
    }
  }
  checkEq(static_cast<long long>(volumes.size()), 3, "volscale: three 0xA3 events");
  if (volumes.size() == 3) {
    checkEq(volumes[0].first, 8, "volscale: the first lands at the 0xE0's tick");
    checkEq(volumes[0].second, 64,
            "volscale: 127 * 127/127 * 64/128 = 63.5 -> 64 (half level while the channel volume is unity)");
    checkEq(volumes[1].second, 50,
            "volscale: setvol 100 under the half scale: 100 * 127/127 * 64/128 = 50");
    checkEq(volumes[2].second, 100, "volscale: scale back to 128 restores the channel volume");
  }
  bool named = false;
  for (const std::string& line : result.stats.diagnostics) {
    if (line.find("volume scale: 2") != std::string::npos) named = true;
  }
  check(named, "volscale: the report names the carried sites");
}

// [11f] THE SEQUENCE'S `volscale` (OoT/MM 0xD9) scales the MASTER level, not a channel's. It is a player-wide
// multiplicand (`level * volscale / 128`); without folding it into the MasterVolumePoint timeline every OoT intro
// played at the wrong level. The channel-scope 0xE0 path is covered by [11e] and stays unchanged.
void testSequenceVolumeScaleFold() {
  std::printf("[11f] the sequence VolumeScale fold: master level * volscale / 128\n");
  MmlSequence mml;
  mml.abi = MmlAbiId::Oot;
  mml.tempo.push_back(MmlTempo{0, 120});
  mml.endTick = 48;
  MmlChannel channel;
  channel.index = 0;
  channel.present = true;
  channel.priority = 0;
  channel.program = -1;
  channel.soundfont = -1;
  channel.endTick = 48;
  MmlLayer layer;
  layer.index = 0;
  layer.endTick = 48;
  layer.commands.push_back(layerNote(0, 60, 8, 100));
  channel.layers.push_back(std::move(layer));
  mml.channels.push_back(std::move(channel));
  placeSequenceCommands(mml, mml.channels[0].layers[0],
                        {sequenceCommand(MmlCommandKind::Volume, 0, {127}),
                         sequenceCommand(MmlCommandKind::VolumeScale, 8, {64}),   // half
                         sequenceCommand(MmlCommandKind::Volume, 16, {100}),      // 50 under the half
                         sequenceCommand(MmlCommandKind::VolumeScale, 24, {128})}  // unity again
  );

  const auto imported = importN64SequenceOnly(mml, abiOf(MmlAbiId::Oot));
  check(imported.ok(), "sequence volscale: import succeeds");
  if (!imported.ok()) return;
  std::vector<std::pair<int, int>> volumes;  // tick, 0xA3 operand
  for (const Event& event : imported.value.sequence.tracks.at(0).events) {
    if (event.category == Category::Control && event.opcode == 0xA3) {
      volumes.emplace_back(static_cast<int>(event.tick), event.operand & 0xFF);
    }
  }
  checkEq(static_cast<long long>(volumes.size()), 4, "sequence volscale: four 0xA3 level points");
  if (volumes.size() == 4) {
    checkEq(volumes[0].first, 0, "sequence volscale: the master volume lands at its tick");
    checkEq(volumes[0].second, 127, "sequence volscale: unity master volume");
    checkEq(volumes[1].first, 8, "sequence volscale: the scale lands at its tick");
    checkEq(volumes[1].second, 64, "sequence volscale: 127 * 64/128 = 63.5 -> 64");
    checkEq(volumes[2].second, 50, "sequence volscale: 100 under the half scale = 50");
    checkEq(volumes[3].second, 100, "sequence volscale: scale back to 128 restores 100");
  }
}

// [11g] THE N64 VELOCITY IS CARRIED ONCE. The import bakes a note's source velocity into a synthetic 0xA8 AND
// keeps it in the note's velocity field. The hub projector must not copy both: a HubNote velocity plus an
// Expression control made the Player apply (v/127)^2 twice. This is the Kokiri Forest "very quiet" half of the
// attenuation report, independent of the GM CC curve.
void testHubVelocityNotDoubleCounted() {
  std::printf("[11g] N64 velocity: the hub carries HubNote::velocity, not a duplicate Expression point\n");
  MmlSequence mml;
  mml.abi = MmlAbiId::Oot;
  mml.tempo.push_back(MmlTempo{0, 120});
  mml.endTick = 48;
  MmlChannel channel;
  channel.index = 0;
  channel.present = true;
  channel.priority = 0;
  channel.program = -1;
  channel.soundfont = -1;
  channel.endTick = 48;
  MmlLayer layer;
  layer.index = 0;
  layer.endTick = 48;
  layer.commands.push_back(layerNote(0, 60, 24, 64));
  channel.layers.push_back(std::move(layer));
  mml.channels.push_back(std::move(channel));

  const auto imported = importN64SequenceOnly(mml, abiOf(MmlAbiId::Oot));
  check(imported.ok(), "hub velocity: import succeeds");
  if (!imported.ok()) return;
  checkEq(imported.value.stats.expressionEvents, 1, "hub velocity: the import bakes one 0xA8");
  akseq::hub::DocumentProjectionOptions options;
  options.sourceDriver = "n64";
  const akseq::hub::DocumentProjectionResult projection =
      akseq::hub::projectDocument(imported.value.sequence, nullptr, options);
  check(projection.projected, "hub velocity: the N64 document projects");
  if (!projection.projected) return;
  checkEq(static_cast<long long>(projection.score.tracks.size()), 1, "hub velocity: one hub track");
  if (projection.score.tracks.empty()) return;
  const akseq::hub::HubTrack& track = projection.score.tracks[0];
  bool hasExpression = false;
  for (const akseq::hub::HubControlPoint& point : track.controls) {
    if (point.param == akseq::hub::HubLevelParam::Expression) hasExpression = true;
  }
  check(!hasExpression, "hub velocity: the baked 0xA8 is not duplicated as a hub Expression point");
  check(!track.notes.empty(), "hub velocity: the note reaches the hub");
  if (!track.notes.empty()) {
    check(track.notes[0].velocity > 0.0 && track.notes[0].velocity < 1.0,
          "hub velocity: the note keeps the source accent in HubNote::velocity");
  }
}

// [11h] THE N64 VIBRATO / PITCH-LFO LANE (docs/200 §200.19). The Gerudo Valley pattern measured over the
// whole corpus: a note starts with vibdepth 0, then 12 ticks later vibdepth 3 turns the vibrato on; the rate
// stays at the source's default 0x800. The import writes the canonical model's 0xB4 (Vibrato: delay
// operand, rate operand, shape) + 0xB5 (VibratoDepth: the depth byte) events with the source's own
// operands, so the EffectRack's Vibrato tab has a lane to show and edit; the hub projection then applies
// the N64 law and carries the physical-unit HubVibrato lane: 5.609375 Hz and 2400*log2(1 + 3/512) =
// 20.23 cents peak-to-peak.
void testVibratoLane() {
  std::printf("[11h] N64 vibrato: the channel depth state becomes model events + a physical-unit hub lane\n");
  MmlSequence mml;
  mml.abi = MmlAbiId::Oot;
  mml.tempo.push_back(MmlTempo{0, 120});
  mml.endTick = 48;
  MmlChannel channel;
  channel.index = 0;
  channel.present = true;
  channel.priority = 0;
  channel.program = -1;
  channel.soundfont = -1;
  channel.endTick = 48;
  MmlLayer layer;
  layer.index = 0;
  layer.endTick = 48;
  layer.commands.push_back(layerNote(0, 60, 48, 100));
  channel.layers.push_back(std::move(layer));
  mml.channels.push_back(std::move(channel));
  placeChannelCommands(mml.channels[0], mml.channels[0].layers[0],
                       {channelCommand(MmlCommandKind::VibratoDepth, 0, {0}),
                        channelCommand(MmlCommandKind::VibratoDepth, 12, {3})});
  const auto imported = importN64SequenceOnly(mml, abiOf(MmlAbiId::Oot));
  check(imported.ok(), "vibrato: import succeeds");
  if (!imported.ok()) return;
  const Sequence& model = imported.value.sequence;
  checkEq(imported.value.stats.vibratoEvents, 2, "vibrato: both depth sites counted");
  checkEq(imported.value.stats.vibratoEventsWritten, 3,
          "vibrato: 1 arm (0xB4) + 2 depths (0xB5) written to the model");
  // THE EFFECTRACK'S VIBRATO TAB READS THE 0xB5 DEPTH POINTS (effect_lanes.cpp deriveAkaoLanes):
  // find them in the model track and check the source's own operands.
  std::vector<const Event*> depths;
  int arms = 0;
  for (const Event& e : model.tracks[0].events) {
    if (e.opcode == 0xB4) {
      ++arms;
      checkEq(e.raw[0], 0, "vibrato: the arm carries the vibdelay operand (0)");
      checkEq(e.raw[1], 64, "vibrato: the arm carries the default vibfreq operand 0x800/32 = 64");
      checkEq(e.raw[2], 0, "vibrato: the OoT/MM shape is 0 (sine)");
    }
    if (e.opcode == 0xB5) depths.push_back(&e);
  }
  checkEq(arms, 1, "vibrato: one 0xB4 arm event opens the Vibrato tab");
  checkEq(static_cast<long long>(depths.size()), 2, "vibrato: two 0xB5 VibratoDepth points");
  if (depths.size() == 2) {
    checkEq(depths[0]->tick, 0, "vibrato: the depth-0 point is at tick 0");
    checkEq(depths[0]->raw[0], 0, "vibrato: the depth-0 point carries operand 0");
    checkEq(depths[1]->tick, 12, "vibrato: the depth-on point is at the command's tick");
    checkEq(depths[1]->raw[0], 3, "vibrato: the depth-on point carries the source's vibdepth 3");
  }
  // THE USER'S REPORT: "I don't see a tab for it". The EffectRack's Vibrato row is inUse from the model's
  // 0xB4/0xB5 events, and its lane carries the two depth points the solver drew.
  {
    const auto rack = akseq::edit::effectRack(model, 0);
    bool vibratoTab = false;
    for (const auto& entry : rack) {
      if (entry.kind == akseq::edit::EffectKind::VibratoDepth && entry.inUse) vibratoTab = true;
    }
    check(vibratoTab, "vibrato: the EffectRack offers the Vibrato tab (inUse) for the N64 track");
    std::size_t vibratoPoints = 0;
    for (const auto& lane : akseq::edit::effectLanes(model, 0)) {
      if (lane.kind != akseq::edit::EffectKind::VibratoDepth) continue;
      vibratoPoints = lane.points.size();
    }
    checkEq(static_cast<long long>(vibratoPoints), 2, "vibrato: the Vibrato tab lane has the 2 depth points");
  }
  akseq::hub::DocumentProjectionOptions options;
  options.sourceDriver = "n64";
  const akseq::hub::DocumentProjectionResult projection = akseq::hub::projectDocument(model, nullptr, options);
  check(projection.projected, "vibrato: the N64 document projects");
  if (!projection.projected || projection.score.tracks.empty()) return;
  const akseq::hub::HubTrack& hubTrack = projection.score.tracks[0];
  checkEq(static_cast<long long>(hubTrack.vibratos.size()), 2,
          "vibrato: the hub lane carries both points");
  if (hubTrack.vibratos.size() == 2) {
    const akseq::hub::HubVibrato& on = hubTrack.vibratos[1];
    checkEq(on.tick, 12, "vibrato: the hub point sits at the same tick");
    checkNear(on.rateHz, 2048.0 * 179.5 / 65536.0, 1e-9,
              "vibrato: hub rateHz is the N64 rate law: 0x800 at 179.5 calls/s = 5.609375 Hz");
    checkNear(on.depthCents, 2400.0 * std::log2(1.0 + 3.0 / 512.0), 1e-9,
              "vibrato: hub depthCents is the N64 depth law: 2400*log2(1+3/512) = 20.23 cents p-p");
    checkEq(on.shape, 0, "vibrato: hub shape 0 (sine)");
    check(!on.freeRunning, "vibrato: not free-running (the N64 driver restarts time at every note-on)");
  }
  // The SM64 law is the same structure with the folded gVibratoCurve and a 240 Hz update clock:
  // 7.5 Hz at the 0x800 default, a triangle, and the asymmetric curve's span in cents.
  mml.abi = MmlAbiId::Sm64;
  const auto sm64 = importN64SequenceOnly(mml, abiOf(MmlAbiId::Sm64));
  check(sm64.ok(), "vibrato: the SM64 variant imports");
  if (sm64.ok()) {
    akseq::hub::DocumentProjectionResult sm64Projection =
        akseq::hub::projectDocument(sm64.value.sequence, nullptr, options);
    check(sm64Projection.projected && !sm64Projection.score.tracks.empty() &&
              sm64Projection.score.tracks[0].vibratos.size() == 2,
          "vibrato: the SM64 variant projects both lane points");
    if (sm64Projection.projected && !sm64Projection.score.tracks.empty() &&
        sm64Projection.score.tracks[0].vibratos.size() == 2) {
      const akseq::hub::HubVibrato& on = sm64Projection.score.tracks[0].vibratos[1];
      checkNear(on.rateHz, 2048.0 * 240.0 / 65536.0, 1e-9,
                "vibrato: SM64 default rate 0x800 is 7.5 Hz at 240/s");
      const double extent = 3.0 / 512.0;
      const double hi = 1.0 + extent * (std::pow(2.0, 120.0 / 127.0) - 1.0);
      const double lo = 1.0 + extent * (std::pow(2.0, -120.0 / 127.0) - 1.0);
      checkNear(on.depthCents, 1200.0 * std::log2(hi / lo), 1e-9,
                "vibrato: SM64 depth is the folded-triangle curve's cents span");
      checkEq(on.shape, 1, "vibrato: the SM64 curve is carried as the triangle shape");
    }
  }
  // The rest of the command set (the corpus never uses it, the format has it): freq, delay, gradient, reset.
  MmlSequence full = mml;
  full.abi = MmlAbiId::Oot;
  full.channels[0].commands.clear();
  placeChannelCommands(full.channels[0], full.channels[0].layers[0],
                       {channelCommand(MmlCommandKind::VibratoFreq, 0, {32}),
                        channelCommand(MmlCommandKind::VibratoDepth, 0, {2}),
                        channelCommand(MmlCommandKind::VibratoDelay, 0, {2}),
                        channelCommand(MmlCommandKind::VibratoDepthLinear, 4, {2, 4, 1}),
                        channelCommand(MmlCommandKind::VibratoReset, 24)});
  const auto fullImported = importN64SequenceOnly(full, abiOf(MmlAbiId::Oot));
  check(fullImported.ok(), "vibrato: the full command set imports");
  if (fullImported.ok()) {
    checkEq(fullImported.value.stats.vibratoRamps, 1,
            "vibrato: the depth gradient site is counted as carried at its target value");
    akseq::hub::DocumentProjectionResult fullProjection =
        akseq::hub::projectDocument(fullImported.value.sequence, nullptr, options);
    check(fullProjection.projected && !fullProjection.score.tracks.empty(),
          "vibrato: the full command set projects");
    if (fullProjection.projected && !fullProjection.score.tracks.empty()) {
      const auto& lane = fullProjection.score.tracks[0].vibratos;
      check(lane.size() >= 3, "vibrato: the full command set produces hub lane points");
      if (lane.size() >= 3) {
        checkNear(lane.front().rateHz, 32.0 * 32.0 * 179.5 / 65536.0, 1e-9,
                  "vibrato: vibfreq 32 sets rate 32*32 at 179.5 calls/s");
        checkEq(lane.front().delayTicks, 17,
                "vibrato: vibdelay 2 = 2*16 calls = 17 model ticks at 120 BPM");
        checkNear(lane.front().depthCents, 2400.0 * std::log2(1.0 + 2.0 / 512.0), 1e-9,
                  "vibrato: vibdepth 2 = 2400*log2(1+2/512) cents p-p");
        checkNear(lane[lane.size() - 2].depthCents, 2400.0 * std::log2(1.0 + 4.0 / 512.0), 1e-9,
                  "vibrato: the gradient command lands at its target depth byte 4");
        checkNear(lane.back().depthCents, 0.0, 1e-12, "vibrato: vibreset turns the lane off (depth 0)");
        checkNear(lane.back().rateHz, 0.0, 1e-12, "vibrato: vibreset also clears the rate");
      }
    }
  }
}

void testSetZeldaOutOfRangeSequenceName() {
  std::printf("[10b-2] Zelda64 out-of-range seq_NNN.aseq name falls back to dense ordinal without OOB\n");
  auto built = buildZeldaSyntheticSet(MmlAbiId::Oot, true);
  check(built.ok(), "oot-seq900: the set image builds");
  if (!built.ok()) return;
  for (auto& blob : built.value.blobs) {
    if (blob.kind == N64BlobKind::Sequence) blob.name = "seq_900.aseq";
  }
  const auto imported = importN64Set(built.value);
  check(imported.ok(), "oot-seq900: importN64Set succeeds");
  if (!imported.ok()) return;
  check(imported.value.hasBank, "oot-seq900: falls back to ordinal 0 and builds bank");
}

// ---- [10] driver ----------------------------------------------------------------------------------
void testSetImport() {
  std::printf("[10] the N1c full set-image import: bank built, bank degraded, refusals, driver route\n");
  testSetSm64FullSet();
  testSetZeldaBuilt();
  testSetZeldaOutOfRangeSequenceName();
  testSetZeldaDegradedNoUses();
  testSetRefusals();
  testSetDriverRoute();
  testSetDeliberateBreaks();
}

}  // namespace

int main() {
  std::printf("n64_import: N64 MML/Audioseq sequence-only import (docs/168 §168.4 N1)\n");
  std::printf("  note: fixture-free by design; the fixtures are constructed MmlSequence values and\n");
  std::printf("        in-test .m64/.aseq/.ctl/.tbl/Audiobank blobs for the N1c full-set path\n");

  testRefusals();
  testSong();
  testSequenceLoopBackEdge();
  testBakeOff();
  testGaps();
  testBendCarry();
  testVolumeScaleFold();
  testSequenceVolumeScaleFold();
  testHubVelocityNotDoubleCounted();
  testVibratoLane();
  testLayerPolicy();
  testTrackCeiling();
  testTieLadder();
  testSetImport();

  std::printf("n64_import: %d passed, %d failed\n", gPassed, gFailed);
  if (gFailed != 0) {
    std::printf("n64_import: FAIL (%d check(s) failed)\n", gFailed);
    return 1;
  }
  std::printf("n64_import: PASS\n");
  return 0;
}


