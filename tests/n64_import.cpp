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
//
// Exit 0 pass / 1 fail (never 3: this target is fixture-free, a SKIP would be a vacuous pass - docs/04 §4.5).

#include "akseq/codec/n64/n64_import.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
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
      "priority: 1 channel(s) state a note priority; the canonical model has no priority operand and the "
      "allocation profile has no source-priority rule, so it is counted and not modelled (G2/P2)",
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
  // `droppedEvents` totals the classes with no canonical home (the priority fact is one of them, G2/P2).
  checkEq(result.stats.droppedEvents, 1, "song: droppedEvents (the stated priority, G2/P2)");
  checkEq(result.stats.emittedEvents, 23, "song: emittedEvents");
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
      "priority: 1 channel(s) state a note priority; the canonical model has no priority operand and the "
      "allocation profile has no source-priority rule, so it is counted and not modelled (G2/P2)",
      "pitch offset: 1 bend/bendfine/freqscale command(s); the canonical note key is an integer semitone and "
      "the model has no static pitch-offset lane, so they are counted and not carried (G5/P5)",
      "vibrato: 2 vibrato command(s) counted and not converted: the model's 0xB4/0xB5 arm is a divisor on the "
      "Player's own LFO clock, and the source byte->rate/depth law is documented for SM64 only while OoT/MM's "
      "unit law is unstated (docs/165 §7.5, docs/166 §4.7, docs/167 §167.4)",
      "envelope: 2 envelope-select/release-rate/sustain site(s) deferred to the bank increment: the model's "
      "per-articulation ADSR is chosen from the instrument's envelope script by measured time (docs/167 "
      "§167.5.2) and that script lives in the soundfont (N2; P6/P8/G4b)",
      "portamento: 1 command(s) counted and approximated: the model's 0xA4 slide is one semitone ramp, while "
      "the source has five modes plus a bit-7 special variant (docs/166 §4.6)",
      "per-note pan: 2 layer pan/stereo/pan-weight command(s); the model's pan is one value per track, so a "
      "per-note or blended pan has no home and is dropped (G9)",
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
  checkEq(result.stats.adsrEvents, 2, "gaps: adsrEvents (envelope select + release rate)");
  checkEq(result.stats.portamentoEvents, 1, "gaps: portamentoEvents");
  checkEq(result.stats.perNotePanEvents, 2, "gaps: perNotePanEvents (pan weight + layer stereo)");
  checkEq(result.stats.randomEvents, 1, "gaps: randomEvents");
  checkEq(result.stats.engineEvents, 1, "gaps: engineEvents");
  checkEq(result.stats.filterEvents, 1, "gaps: filterEvents");
  checkEq(result.stats.selfModifyingEvents, 1, "gaps: selfModifyingEvents");
  checkEq(result.stats.volumeApproximations, 1, "gaps: volumeApproximations (volume mode)");
  checkEq(result.stats.reverbIndexSites, 1, "gaps: reverbIndexSites (G3b)");
  checkEq(result.stats.unmappedEvents, 2, "gaps: unmappedEvents (mute + unknown)");
  checkEq(result.stats.unknownCommands, 1, "gaps: unknownCommands");
  checkEq(result.stats.programSites, 1, "gaps: programSites (the soundfont summary)");
  checkEq(result.stats.droppedEvents, 10, "gaps: droppedEvents totals the dropped classes");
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
      "priority: 1 channel(s) state a note priority; the canonical model has no priority operand and the "
      "allocation profile has no source-priority rule, so it is counted and not modelled (G2/P2)",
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

}  // namespace

int main() {
  std::printf("n64_import: N64 MML/Audioseq sequence-only import (docs/168 §168.4 N1)\n");
  std::printf("  note: fixture-free by design; the fixtures are constructed MmlSequence values\n");

  testRefusals();
  testSong();
  testBakeOff();
  testGaps();
  testLayerPolicy();
  testTrackCeiling();
  testTieLadder();

  std::printf("n64_import: %d passed, %d failed\n", gPassed, gFailed);
  if (gFailed != 0) {
    std::printf("n64_import: FAIL (%d check(s) failed)\n", gFailed);
    return 1;
  }
  std::printf("n64_import: PASS\n");
  return 0;
}
