// Akao Sequencer — Nintendo 64 "Audioseq"/Music Macro Language: the SEQUENCE-ONLY import into the canonical model.
//
// WHAT THIS IS. docs/167 §167.2.7 splits the N64 input family in two the way the NDS split (`nds_seq.h` +
// `nds_import.h`) did: `decodeMmlSequence` (mml_seq.h) turns one MML sequence blob into a neutral, fully
// linearised command list, and THIS module maps that neutral form onto the canonical `codec::akao::Sequence`
// the Player, the editor and the hub already understand. The mapping is deliberately lossy: the canonical
// model cannot carry an MML opcode or a source construct its vocabulary lacks, so every fact that does not
// land in the model is COUNTED in `N64ImportStats` and NAMED in a deterministic English report line. No
// silent drops (docs/167 §167.4 "The report contract", docs/168 §168.4 acceptance item 7).
//
// WHY THE CANONICAL MODEL (docs/167 decision Q3, recorded in §167.11.1). Day-one playback/editing/hub through
// the existing AKAO projection; no writer exists that would justify a native source-byte path. The source's
// identity lives OUTSIDE the model (the catalogue row and `ImportedSong::sourceDriverId`), exactly as the NDS
// importer sets `sequence.driver = SourceDriver::Akao` while the shell shows "NDS SDAT/SSEQ"
// (docs/167 §167.2.10; `core/src/codec/nds/nds_import.cpp:980`).
//
// WHAT THIS INCREMENT DOES **NOT** DO (docs/168 N1): no bank. `result.bank` is an EMPTY `play::AkaoBank` and
// `hasBank == false`; `bankLabel` says so. The document has structure but plays nothing until N2 transccodes
// the soundfont/bank. N1's whole job is the checkable structure: notes, ticks, tempo, control events, loop,
// report and stats.
//
// ---------------------------------------------------------------------------------------------------------
// THE MAPPING, IMPLEMENTED VS DEFERRED (one row per docs/167 §167.4 lane that applies to a sequence-only import)
// ---------------------------------------------------------------------------------------------------------
// CARRIED (a canonical event is emitted; the count is asserted by tests/n64_import.cpp):
//   * note command                     -> note event (pitch-class/duration opcode byte, `duration`, `key`) plus
//                                         `Tie` events for a gate longer than the model's longest note length.
//                                         `gateTicks` is the SOUNDING duration in ticks (docs/165 §7.2 SM64
//                                         `G*L/256`, docs/166 §4.6 OoT gate-percentage: the decoder states it).
//   * velocity (P1/G1)                 -> baked into `0xA8 Expression` =
//                                         `round(127 * (velocity/127)^2)` at the note, emitted on change (the
//                                         docs/166 §4.6 squared law; the NDS law docs/121 §4.6). The model has
//                                         no per-note velocity; the source value is counted (`velocityBakedNotes`)
//                                         and the report says so. `N64ImportOptions::bakeVelocity` can turn the
//                                         bake off (the report then still counts the velocities) - it exists so
//                                         the test can prove the bake is doing something.
//   * tempo map                        -> `0xE8` period events, operand `lround(BPM * 214.998204)` (the FF7
//                                         driver's own divisor, `akao_effect_map.h:108`; the same conversion the
//                                         NDS import uses, `nds_import.cpp:460-462`). Both grids are 48 ticks per
//                                         quarter (`codec::akao::kPpqn`), so NO rescale (docs/167 §167.4).
//   * channel vol / change vol         -> `0xA3 Volume`; the UQ4.4 `gain` and the sequence-level master volume
//                                         are folded into that single byte (the DS import's level-fold precedent).
//   * channel pan                      -> `0xAA Pan` (0..127 direct; both sides centre on 64).
//   * reverb send (Q6/P3/G3)           -> `0xC2 ReverbOn` once + `0xEA ReverbDepth` = `round(send/127 * 10240)`
//                                         (`chip::kPsxReverbDepthFullWet`) on each track of the channel; a send
//                                         returning to 0 emits `0xC3 ReverbOff`. The N64 AL aux-bus CHARACTER is
//                                         named as the target's preset in the report - the send is never dropped.
//   * legato / nolegato                -> `0xD0 LegatoOn` / `0xD1 LegatoOff` (the model has the pair; hub has no
//                                         lane, reported as G14 when carried).
//   * caller-supplied song loop (G6)   -> one `0xC8 LoopStart` + `0xC9 LoopUntil(fn)` / `0xCA LoopAgain` pair on
//                                         every kept track, at the caller's ticks. The neutral decoder expands
//                                         flow and does NOT expose the source's per-channel loop ticks, so N1
//                                         takes the loop from the caller (the set/ROM layer knows the container's
//                                         loop, docs/168 N4) and says so in the report. 0xC9 carries the count when
//                                         `loopPasses > 0`, else 0xCA.
//   * End                              -> `0xA0 End` at each track's end (the canonical track terminates).
//
// COUNTED AND NAMED, NOT CARRIED (no canonical home; one report line each, counts asserted by the test):
//   * priority (G2/P2)                 stats.priorityEvents          (`MmlChannel::priority` summary)
//   * bend/bendfine/freqscale (G5/P5)  stats.pitchBendEvents         (static pitch offset has no lane)
//   * vibrato family                   stats.vibratoEvents           (arm exists 0xB4/0xB5 but the source's
//                                                                     byte->Hz/cents law is per-ABI and only
//                                                                     SM64's is documented; OoT/MM's unit law
//                                                                     is unstated - docs/166 §4.7, §167.4)
//   * envelope select/release/sustain  stats.adsrEvents              (deferred to N2: the model's ADSR comes
//   (P6/P8/G4b)                                                       from the instrument's envelope script,
//                                                                     chosen by measured time - §167.5.2)
//   * portamento                       stats.portamentoEvents        (0xA4 is one semitone ramp; the source has
//                                                                     five modes + a bit-7 special variant)
//   * per-note pan / stereo / panweight stats.perNotePanEvents       (G9)
//   * random/variation (G10)           stats.randomEvents
//   * sequence IO / engine messages    stats.engineEvents            (G11)
//   * filters (G13)                    stats.filterEvents
//   * self-modifying stores (G7)       stats.selfModifyingEvents
//   * volume mode / relative volume    stats.volumeApproximations    (folded into the absolute 0xA3 bake)
//   * anything else                    stats.unmappedEvents          (one sorted "not carried" line)
//   * notes the engine suppresses      stats.suppressedNotes         (final key outside 0..127; the format
//                                                                     mutes them - counted, nothing to import)
// DEFERRED TO N2/N3 (a stage, not a gap; named so nobody thinks it was lost):
//   * program/soundfont selection      -> the bank resolves programs; no 0xA1 in sequence-only mode
//   * layer policy G12                 -> `Flatten` gives every (channel, layer) with notes its own track; the
//                                         mapping and any drop are reported.
//
// THE CHANNEL-SCOPE COMMAND LOCATION. The neutral form's channel-context commands (vol/pan/gain/reverb/bend/
// vibrato/...) have to come from somewhere. The committed `mml_seq.h` at HEAD carries them nowhere (MmlChannel
// had only the `priority`/`program`/`soundfont` summaries); the parser increment appends
// `std::vector<MmlCommand> commands` to `MmlChannel` and `MmlSequence` (message from n64-parser, task-7). This
// mapper therefore collects channel/sequence commands from the appended vectors WHEN THEY EXIST (a compile-time
// detection trait, `HasCommandsField` in the .cpp - no build flag, no edit needed when they land) and falls
// back to scanning every layer's command list for a command whose `section` names that scope. Both sources are
// merged and deduplicated by (kind, tick, opcode, args), then applied in tick order, so the model gets one
// channel event per state change whatever path produced it. `tests/n64_import.cpp` places its channel commands
// through the same trait, so it compiles and asserts against EITHER header state and its expected model is
// identical.
//
// This module is data: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/mml_seq.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// THE IMPORT'S OPTIONS. Kept close to docs/167 §167.2.7; the bank's options (`N64BankOptions`) are declared by
// the N2 `n64_bank.h` and are therefore not referenced here yet.
struct N64ImportOptions {
  bool mergeEmptyTracks = true;  // mirrors ImportOptions; a track with no notes is dropped and counted
  int maxModelTracks = codec::akao::kMaxModelTracks;  // 64
  // HOW A CHANNEL'S LAYERS BECOME MODEL TRACKS (docs/167 §167.2.10). `Flatten` gives every (channel, layer)
  // that carries notes its own model track - the model is monophonic per track and layered notes overlap, so
  // they cannot share one. `FirstLayerOnly` keeps one track per channel and REPORTS the other layers' notes as
  // dropped. Default Flatten: silence is worse than a track count.
  enum class LayerPolicy : std::uint8_t { Flatten = 0, FirstLayerOnly = 1 };
  LayerPolicy layerPolicy = LayerPolicy::Flatten;

  // THE SONG-LEVEL LOOP, supplied by the caller (see the header's LOOP row). Both ticks must be >= 0 for a loop
  // pair to be emitted; -1 means "the caller states no loop" and NOTHING is emitted (a loop is never guessed
  // from repeated bytes - docs/158 §158.5 item 5). `loopStartTick < loopEndTick` is required.
  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;
  // The source's own pass count for the loop: 0 = infinite (`0xCA LoopAgain`), > 0 = a counted loop
  // (`0xC9 LoopUntil`, operand = this count). The format's counted `loop` command carries it.
  int loopPasses = 0;

  // P1/G1: bake each note's velocity into `0xA8 Expression` (the documented law, and the default because the
  // canonical model has no per-note velocity). False keeps the source velocity only in the stats/report, which
  // is what a future editable Velocity lane would want - it also makes the bake falsifiable in the test.
  bool bakeVelocity = true;

  // WHICH TARGET PRESET THE CARRIED SEND PLAYS THROUGH (Q6/G3/P3). The N64 AL aux bus has no PSX preset
  // mapping (G3b), so the sequence header must name the TARGET's preset for a carried send to be audible at
  // all: `reverbType == 0` makes the Player configure its reverb unit with no preset and the 0xC2/0xEA events
  // then carry a send that cannot sound - exactly the silent drop Q6 forbids. The default is Hall (4), the
  // preset the project's own SNES-echo conversions emit (`psxReverbFromEchoDelay`); the report names the
  // choice, and the user can change it in DSP Reverb. Only used when the import carries at least one send; a
  // source that states no send leaves `reverbType` 0 (dry), like the NDS import.
  int targetReverbType = 4;
};

// THE TALLY OF A SEQUENCE-ONLY IMPORT: what the source carried, what the model got, and what was approximated
// or dropped. Every "dropped" class named in the header's table has a counter here and exactly one report line
// in `diagnostics` when non-zero (docs/167 §167.4's report contract; the NDS `NdsImportStats` shape).
struct N64ImportStats {
  // ---- the source side (what the neutral decode handed in) ----
  int sourceChannels = 0;   // channels with `present == true`
  int sourceLayers = 0;     // layers under those channels
  int sourceCommands = 0;   // commands across every layer command list (+ channel/sequence lists when present)
  int sourceNotes = 0;      // Note/NoteNoDelay/NoteVelocityGate/ShortNote commands seen

  // ---- the model side ----
  int keptTracks = 0;
  int droppedTracks = 0;       // (channel, layer) pairs with notes that the track ceiling or policy dropped
  int droppedLayerNotes = 0;   // notes in those dropped layers (never a silent loss)
  int notes = 0;               // model note events emitted
  int ties = 0;                // model tie events emitted (a gate longer than the longest note byte)
  int rests = 0;               // 0 for this family (the MML has no rest command; a delay is not a rest)
  int emittedEvents = 0;       // every model event written, End included
  int tempoEvents = 0;         // 0xE8 period events
  int transposeEvents = 0;     // transpose COMMANDS seen; the decoder already baked them into the note keys
  int callExpansions = 0;      // CALL commands the decoder left in the neutral form (normally 0: inlined)
  int loopPasses = 0;          // counted-loop passes the decoder unrolled (sum of MmlLayer::unrollPasses)
  int jumpsFollowed = 0;       // jump/branch commands left in the neutral form (loop back-edges)
  int unknownCommands = 0;     // MmlCommandKind::Unknown / Reserved commands seen

  // ---- effect classes CARRIED as model events ----
  int volumeEvents = 0;     // 0xA3 Volume (master volume, channel volume and gain folded)
  int expressionEvents = 0; // 0xA8 Expression, including the velocity bake
  int panEvents = 0;        // 0xAA Pan (channel pan and layer pan)
  int reverbSendEvents = 0; // 0xC2/0xC3 ReverbOn/Off + 0xEA ReverbDepth
  int reverbIndexSites = 0; // source reverb PRESET index sites (G3b: no model home, counted)
  int legatoEvents = 0;     // 0xD0/0xD1
  int programSites = 0;     // channels that state an instrument/soundfont (deferred to N2)

  // ---- effect classes COUNTED, NOT CARRIED (each named in diagnostics when non-zero) ----
  int priorityEvents = 0;
  int velocityBakedNotes = 0;    // source velocity fields seen (baked when bakeVelocity, else counted only)
  int pitchBendEvents = 0;       // bend/bendfine/freqscale sites (G5/P5)
  int vibratoEvents = 0;         // vibrato family sites (counted; law not settled for OoT/MM)
  int adsrEvents = 0;            // envelope select / release rate / sustain sites (deferred to N2)
  int portamentoEvents = 0;
  int perNotePanEvents = 0;      // per-note/stereo/pan-weight sites (G9)
  int randomEvents = 0;          // G10
  int engineEvents = 0;          // G11 (sequence IO, messages, pool/channel management)
  int filterEvents = 0;          // G13
  int selfModifyingEvents = 0;   // G7
  int volumeApproximations = 0;  // volume mode / relative volume folded into the absolute bake
  int unmappedEvents = 0;        // every remaining class, named in one sorted "not carried" line
  int suppressedNotes = 0;       // notes whose final key is outside 0..127 (the engine mutes them)
  int shortGates = 0;            // gates shorter than the model's shortest note length (reported)

  int loops = 0;       // tracks carrying a 0xC8/0xC9|0xCA pair (all kept tracks when a loop is supplied)
  int droppedEvents = 0;  // total of the DROPPED classes (priority, pitch offsets, per-note pan, random,
                          // engine IO, filters, self-modifying stores, unmapped); approximations and N2
                          // deferrals are counted in their own fields and are NOT part of this total
  double sequenceSeconds = 0.0;  // the converted timeline's length at the source's tempo map (reported)

  // DETERMINISTIC ENGLISH REPORT LINES, in a FIXED order (the tests pin the ordered set - docs/168 §168.4
  // item 7). Every applicable gap appears here exactly once; a fact the source did not state is absent.
  std::vector<std::string> diagnostics;
  void note(std::string text);
};

// THE IMPORT RESULT. `sequence` is the canonical model (driver == SourceDriver::Akao); `bank` is EMPTY in N1.
struct N64Import {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;   // N1: empty by design (hasBank == false) - the report line says so
  N64ImportStats stats;
  MmlSequence mml;       // the neutral decode, kept for provenance/report
  MmlAbiId abi = MmlAbiId::Unknown;
  std::string bankLabel;  // "N64 sample bank (EMPTY: ...)"
  std::string versionText;  // "N64 MML (sm64 ABI)", "N64 MML (oot ABI)", "N64 MML (mm ABI)"
  std::string gameName;     // from the set/ROM layer; empty in N1
  bool hasBank = false;     // the NDS `hasBank` convention: false says "sequence-only"
};

// THE SEQUENCE-ONLY IMPORT (docs/168 N1's acceptance path).
//
// `mml` is the neutral decode and `abi` the table it was decoded with: the caller passes BOTH instead of the
// raw bytes because the parser increment owns the walker (docs/167 §167.2.7's byte-span draft is the N3/N4
// product signature, `importN64Set`; this is its sequence-only core, so the mapping can be tested with a
// hand-built `MmlSequence` and no fixtures).
//
// Refusals (a named `Result` error, never a guess):
//   * `abi.id == MmlAbiId::Unknown` -> UnsupportedValue (the mapping needs an ABI's timing/instrument space);
//   * `mml.abi` names a DIFFERENT known ABI than `abi.id` -> UnsupportedValue, naming both (docs/167 §167.2.3:
//     a stream that two ABIs accept is refused by name, never decided by order).
// Everything else is a VALUE: whatever the model cannot carry is counted and named in `stats.diagnostics`.
[[nodiscard]] Result<N64Import> importN64SequenceOnly(const MmlSequence& mml, const MmlAbi& abi,
                                                      const N64ImportOptions& options = {});

}  // namespace akseq::codec::n64
