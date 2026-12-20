// Akao Sequencer — Nintendo 64 "Audioseq"/Music Macro Language: the canonical-model import.
//
// TWO ENTRY POINTS, one mapper (docs/167 §167.2.7, docs/168 §168.4 N1 + §168.7 N4a):
//   * `importN64SequenceOnly` — N1: a neutral `MmlSequence` (the walker's output) becomes the canonical model
//     with an EMPTY bank; the checkable structure + report. Its fixtures are hand-built values, no set needed.
//   * `importN64Set` — N1c: the FULL set-image import that ties the landed modules together: pick the
//     sequence blob out of an `N64SetImage` (n64_set.h), resolve the ABI from the set's hint / descriptor
//     tables, decode it (`decodeMmlSequence`), build the bank (`parseSm64BankSet` + collectSm64ProgramUses +
//     `buildN64Bank` for SM64; the soundfont parser + a NAMED degraded result for Zelda64 while its transcode
//     path is not built), then run the SAME canonical mapper and return one `N64Import` with the bank, the
//     merged decode/bank/import stats and the report. No second mapper exists: both paths fill `N64Import`
//     through the same internal `mapDecodedSequence`.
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
// ---------------------------------------------------------------------------------------------------------
// THE FULL SET IMPORT (N1c): SHAPES, ABI DETECTION, BANK PATH, AND WHAT DEGRADES
// ---------------------------------------------------------------------------------------------------------
// THE SET IMAGE is docs/167 §167.2.8's `N64SetImage` (n64_set.h): one in-memory bundle of AudioTables /
// Sequence / Soundfont / SampleBank (/ SfxTable / EngineTable) blobs. `importN64Set(const N64SetImage&)` takes
// a built or parsed image; the span overload runs `parseSetImage` first (so a driver's `InputBytes::image`
// is directly importable). The envelope's own refusals come from `parseSetImage` unchanged.
//
// SEQUENCE SELECTION: `N64ImportOptions::sequenceIndex` (default 0) indexes the set's Sequence blobs in table
// order; out of range is a named `UnsupportedValue` refusal, never a silent first-blob fallback. The chosen
// index and the blob's name (when the builder knows it) are in the report.
//
// ABI DETECTION (docs/167 §167.2.9's "the set's hint or its descriptor tables", in this precedence):
//   1. `N64ImportOptions::abi`, when known — the set/ROM layer's own claim (docs/167 §167.2.7's field);
//   2. `N64SetImage::abiHint`, when known — what the container recorded;
//   3. the AudioTables descriptor payload (n64_set.h `parseAudioTables`), by SHAPE: any `Sm64*` table kind is
//      the SM64 shape (SM64 alone); `SoundfontTable` / `SequenceTable` / `SampleBankTable` / `SequenceFontList`
//      is the Zelda64 shape (Oot/Mm — the two share one format family and differ in their tables, so the shape
//      alone cannot choose between them and a set that names neither is REFUSED, never guessed).
// A claim that contradicts the descriptor shape is a named refusal. A set that states neither a hint nor a
// descriptor payload is refused with the fix named (supply options.abi or a set with descriptors). The report
// names the source the resolved ABI came from.
//
// THE BANK PATH, per model:
//   * SM64 (`MmlAbi::BankModel::Sm64Ctl`, docs/168 N2b — BUILT today): the Soundfont blob is sound_data.ctl
//     and the SampleBank blob is sound_data.tbl; `parseSm64BankSet` parses them, the sequence's bank-set list
//     (gBankSetsData, docs/165 §0 fact 16/§10.7) is decoded from the AudioTables payload's `Sm64BankSets` aux
//     when present and its index count agrees with the set's Sequence blobs, `collectSm64ProgramUses` resolves
//     every note's (bank, instrument operand, key), and `buildN64Bank` transcodes the used samples into a PS1
//     bank. `result.bank`, `samples`, `instrumentRows`, `programArtIds` and `hasBank = true` are filled.
//     THE PROGRAM BAKE (docs/167 §167.5.3, docs/168 §168.6 N3) runs on top of that hand-off: every model note
//     is resolved through the SAME walk's `N64ProgramUseSite` list to its use, that use's
//     `N64BankBuild::modelProgram` (the 0xA1 operand: melodic 0..63, drums 64+index) is looked up, and a
//     canonical `0xA1 ProgramChange` is emitted on the note's track whenever the program changes (so key
//     splits and drums carry their own 0xA1). An unresolved note emits nothing, keeps the previous program,
//     and is counted (`unresolvedProgramNotes`). The sequence-only entry point has no bank, so it bakes no
//     program changes - its report line says so.
//     THE LOOP-PLAN FALLBACK LADDER (docs/167 §167.5.5) keeps a looped sample from dropping its use: the exact
//     28-sample grid is the default, a block-grid snap with the residual reported is the fallback, and a
//     one-shot encode with the loop dropped (named in the report) is the last resort. The report's transcode
//     line names `loop fallback <n> row(s)` / `loop dropped <n> row(s)` when either rung was used.
//   * Zelda64 (`OotSoundfont`, docs/168 N2's parallel task — NOT BUILT yet): the AudioTables payload's
//     SoundfontTable / SampleBankTable / SequenceFontList tables are parsed, the sequence's font list is
//     resolved (docs/166 §3.4 law over the payload's raw `SequenceFontList` aux), each referenced soundfont
//     is parsed with `parseSoundfont`, and every sample's payload span is resolved with `resolveSampleSpan`.
//     Then `buildN64Bank` is ATTEMPTED and its named refusal (the OotSoundfont model) is reported: the result
//     is the sequence's canonical model with an EMPTY bank, `hasBank == false`, a `bankLabel` that says the
//     bank was not built and WHY, and the parsed font/sample tallies. NO 0xA1 events are invented for it
//     (there is no bank to point them at). This is a DEGRADED import, never a crash and never a half-built
//     bank. When the parallel transcode lands, the builder's uses become the bake's input through the same
//     plan and the branch wires up without a second mapping path.
//
// DEGRADED vs REFUSED. A STRUCTURAL fault is a named `base::Result` error and produces no half-import: a bad
// set envelope, no Sequence blob, an out-of-range sequence index, an unknown/contradictory ABI, a corrupt
// AudioTables descriptor payload. A BANK-PATH fault is a degraded VALUE with the model intact and the reason
// named in the report: missing SM64 .ctl/.tbl blobs, a `.ctl`/`.tbl` parse refusal, a bank build refusal, the
// Zelda64 transcode not being built. The sequence is decoded and its model is real either way; only `hasBank`
// and the `bank:` report lines change. This is the difference from a sequence-only import, which is a caller
// choice, not a degradation.
//
// THE REPORT, FULL SET FORM (fixed order; every line conditional on the fact being stated):
//   set: <source name>; <N> blob(s): AudioTables xA, Sequence xS, Soundfont xF, SampleBank xB[, ...]
//   abi: <name> (from <the caller's override|the set image's hint|the descriptor tables>)
//   sequence: blob <i> ['<name>'] (<bytes> byte(s))
//   decode: <the walker's diagnostic lines, walk order>
//   decode: <commands> command(s), <notes> note(s), <unknown> unknown command(s), ... (the walker's census)
//   bank: <the bank status lines: one summary + the bank module's own diagnostics, each prefixed "bank: ">
//   <the canonical mapping lines: tracks -> ... -> not-carried, exactly as the sequence-only report has them,
//    except the `program:` line knows whether a bank was built>
// The sequence-only report keeps its own fixed set (source -> decode -> bank: EMPTY -> mapping).
//
// ---------------------------------------------------------------------------------------------------------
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
// CARRIED (the pitch-bend carry, 2026-11-10 audit round - the G5/P5 fix):
//   * bend / bendfine / freqscale      -> the Player's two PERSISTENT absolute pitch registers: `0xC0
//                                         Transpose` (whole semitones) + `0xD8 Tuning` (absolute residual on
//                                         its 9.375-cent grid). The source state is ONE channel register
//                                         (`channel->freqScale`, decomp seqplayer.c:1391/:1398/:1405): `bend`
//                                         writes 2^(v/127), `bendfine` 2^(v/762), `freqscale` v/32768, and the
//                                         register multiplies every note until the next command replaces it.
//                                         Layer `bendfine` (0xCE) is the same one scope down (`layer->bend`,
//                                         applied at note time, seqplayer.c:840/:1033) and composes
//                                         multiplicatively - additively in semitones - with the channel
//                                         register. NOT `0xA4` slides: the Player clears a slide at every
//                                         note-on, which would drop state the engine keeps. The registers
//                                         survive note-ons by their own law, so a carried bend retunes
//                                         sounding voices and every note after it, exactly like the engine.
//                                         `stats.pitchBendEvents` counts the SITES; `stats.bendCarryEvents`
//                                         the model events written; `stats.bendClampEvents` the offsets too
//                                         wide for the registers (freqscale below 1/4096th).
//
// THE N64 VIBRATO / PITCH-LFO FAMILY (docs/245) IS CARRIED: the channel's vibrato state timeline
// becomes the canonical model's own 0xB4 Vibrato {delay, rate, shape} + 0xB5 VibratoDepth {depth byte}
// CONTROL events on every track the channel became. The operands are the source's N64 bytes, so the
// EffectRack's Vibrato tab appears and edits them like any other document; the hub projection applies
// the N64 rate/depth law for an `n64` source and turns the pair into `HubVibrato` lane points in
// physical units. `stats.vibratoEvents` counts the source sites; `stats.vibratoEventsWritten` the model
// events. The rate/depth GRADIENT commands (0xE1/0xE2) are carried at their target value: the hub has
// no vibrato ramp lane, so `vibratoRamps` names those sites and the report line says so.
//
// COUNTED AND NAMED, NOT CARRIED (no canonical home; one report line each, counts asserted by the test):
//   * priority (G2/P2)                 stats.priorityEvents          (`MmlChannel::priority` summary)
//   * envelope select/release/sustain  stats.adsrEvents              (deferred to N2: the model's ADSR comes
//   (P6/P8/G4b)                                                       from the instrument's envelope script,
//                                                                     chosen by measured time - §167.5.2)
//   * portamento                       stats.portamentoEvents        (LAYER scope is CARRIED since the
//                                                                     2026-11-10 audit: the note sounds from
//                                                                     `portamentoTargetNote` and ramps into
//                                                                     its own pitch, decomp seqplayer.c:951-1014
//                                                                     - modes 1/3/5 start at the target, 2/4 at
//                                                                     the note; special-mode glide = delay*time/
//                                                                     258 ticks, non-special = ceil(0.744*time)
//                                                                     updates at 180 Hz; carried through the
//                                                                     same 0xC0+A4 registers as the bends. A
//                                                                     CHANNEL-scope portamento command has no
//                                                                     decomp home and stays counted)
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
#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/mml_seq.h"
#include "akseq/codec/n64/n64_bank.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/edit/effect_lanes.h"  // akseq::edit::NoteVelocities (native velocity lane)
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// THE IMPORT'S OPTIONS. Kept close to docs/167 §167.2.7; the bank's own options (`N64BankOptions`,
// n64_bank.h) are carried here because `importN64Set` builds the bank with them.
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

  // ---- N1c / importN64Set only --------------------------------------------------------------------------
  // WHICH SEQUENCE BLOB of a set image to import (docs/167 §167.2.8): the index into the set's Sequence blobs
  // in table order. Out of range is a named refusal. 0 = the set's first/primary sequence.
  int sequenceIndex = 0;
  // THE SET/ROM LAYER'S OWN ABI CLAIM (docs/167 §167.2.7), when it knows better than the set does. Unknown =
  // infer from the set (its `abiHint`, then the descriptor tables' shape). A claim that contradicts the
  // descriptor shape is a named refusal.
  MmlAbiId abi = MmlAbiId::Unknown;
  // THE BANK BUILDER'S OPTIONS (docs/167 §167.2.5/§167.5.7): the SPU base, the ARAM window, the resample
  // policy, the loop solver. `songLabel` is set by the import from the set's sequence when left empty.
  N64BankOptions bank{};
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
  int programChanges = 0;   // 0xA1 ProgramChange events baked from the resolved program uses
                            // (docs/167 §167.5.3; a built bank is required - see `BankBuilt` below)
  int unresolvedProgramNotes = 0;  // notes whose source use did not resolve: no 0xA1, previous program kept

  // ---- effect classes COUNTED, NOT CARRIED (each named in diagnostics when non-zero) ----
  int priorityEvents = 0;
  int velocityBakedNotes = 0;    // source velocity fields seen (baked when bakeVelocity, else counted only)
  int pitchBendEvents = 0;       // bend/bendfine/freqscale sites (carried since the 2026-11-10 audit: see
                                 // the CARRIED block above; sites stay counted so the report line can total
                                 // them, and they are NOT part of `droppedEvents` any more)
  int bendCarryEvents = 0;       // 0xC0 Transpose + 0xD8 Tuning events written for those sites
  int bendClampEvents = 0;       // carried offsets clamped to the registers' range (freqscale extremes)
  int vibratoEvents = 0;         // vibrato family sites (carried since docs/245: see the CARRIED block;
                                 // sites stay counted so the report line can total them)
  int vibratoEventsWritten = 0;  // 0xB4/0xB5 vibrato events written to the model (one copy per model track)
  int vibratoRamps = 0;          // rate/depth gradient sites carried at their TARGET value (no hub ramp lane)
  int adsrEvents = 0;            // envelope select / release rate / sustain sites (deferred to N2)
  int portamentoEvents = 0;
  int portamentoGlides = 0;      // layer-scope portamento sites carried as per-note glide-ins
  int portamentoCutShort = 0;    // glides a channel bend's register write landed inside (the bend wins)
  int perNotePanEvents = 0;      // stereo/headset PAN-LAW sites (channel `effects`, layer `stereo`; G9). The pan
                                 // POSITIONS themselves are carried: layer `notepan` blended with the channel
                                 // pan at the sequence's `panweight`, emitted as 0xAA (applyPanLaw)
  int randomEvents = 0;          // G10
  int engineEvents = 0;          // G11 (sequence IO, messages, pool/channel management)
  int filterEvents = 0;          // G13
  int selfModifyingEvents = 0;   // G7
  int volumeApproximations = 0;  // volume mode / relative volume folded into the absolute bake
  int unmappedEvents = 0;        // every remaining class, named in one sorted "not carried" line
  int suppressedNotes = 0;       // notes whose final key is outside 0..127 (the engine mutes them)
  int shortGates = 0;            // gates shorter than the model's shortest note length (reported)
  int sampleDerivedGates = 0;    // delay-0 notes whose gate came from the resolved sample's PCM length
                                 // (docs/166 §4.6's own law; the round-2 audit's SFX fix)
  int volumeScaleEvents = 0;     // 0xE0 volexp/setvolscale applied as the fold's third volume multiplicand
                                 // (value/128, seqplayer.c:1385; counted-only before the round-2 audit)

  int loops = 0;       // tracks carrying a 0xC8/0xC9|0xCA pair (all kept tracks when a loop is supplied)
  int droppedEvents = 0;  // total of the DROPPED classes (priority, stereo/headset pan law, random,
                          // engine IO, filters, self-modifying stores, unmapped); approximations, the
                          // carried bend sites and N2 deferrals are counted in their own fields and are
                          // NOT part of this total
  double sequenceSeconds = 0.0;  // the converted timeline's length at the source's tempo map (reported)

  // ---- N1c / importN64Set: the walker's census and the bank path ------------------------------------
  MmlDecodeStats decode;          // `decodeMmlSequence`'s own tally (zero for the sequence-only entry point)
  bool bankBuildAttempted = false;
  bool bankBuilt = false;         // == the result's `hasBank`
  int bankRecords = 0;            // SM64: ALSeqFile bank records parsed; Zelda64: soundfonts parsed
  int bankUses = 0;               // SM64: unique program uses the sequence needs
  int bankUsesResolved = 0;
  int bankUsesUnresolved = 0;
  int bankArticulations = 0;      // == bank.articulations.size()
  int bankSamples = 0;            // distinct transcoded sample payloads
  int bankSourceSampleBytes = 0;
  int bankEncodedSampleBytes = 0;
  int bankLoopedSamples = 0;
  int bankLoopFitSamples = 0;      // looped rows the exact grid refused that the block-grid snap encoded
  int bankLoopDroppedSamples = 0;  // rows both rungs refused: one-shot, the loop is not in the model
  bool bankWorstSnrCappedAt100 = false;  // the 0.0 dB sentinel: every measured encode round trip > 100 dB
  int bankEnvelopeSaturated = 0;
  bool bankFitsAram = true;
  double bankWorstSnrDb = 0.0;
  int bankWorstLoopCents = 0;
  int zeldaFonts = 0;             // Zelda64: soundfonts parsed from the sequence's font list
  int zeldaSamplesResolved = 0;   // Zelda64: sample payload spans resolved against the sample bank
  int zeldaSamplesRefused = 0;

  // DETERMINISTIC ENGLISH REPORT LINES, in a FIXED order (the tests pin the ordered set - docs/168 §168.4
  // item 7). Every applicable gap appears here exactly once; a fact the source did not state is absent.
  std::vector<std::string> diagnostics;
  void note(std::string text);
};

// THE IMPORT RESULT. `sequence` is the canonical model (driver == SourceDriver::Akao). `bank` is EMPTY for a
// sequence-only import and for a degraded set import (then `hasBank == false`); it is the transcoded PS1 bank
// for a full set import whose bank path is built.
struct N64Import {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;   // empty when hasBank == false; the report/label says why
  // THE NATIVE RENDERER MATERIAL (docs/189 189.18): the bank build's VADPCM-decoded PCM, parallel to
  // `bank.articulations`; empty when the bank path did not build, so a renderer can refuse by name rather than play silence.
  N64NativeBank nativeBank;
  N64ImportStats stats;
  MmlSequence mml;       // the neutral decode, kept for provenance/report
  MmlAbiId abi = MmlAbiId::Unknown;
  std::string bankLabel;  // "N64 sample bank (EMPTY: ...)" or the built bank's identity
  std::string versionText;  // "N64 MML (sm64 ABI)", "N64 MML (oot ABI)", "N64 MML (mm ABI)"
  std::string gameName;     // from the set/ROM layer; empty for a sequence-only import
  bool hasBank = false;     // the NDS `hasBank` convention

  // ---- N1c: the bank build's rows, in the §167.2.7 shapes ------------------------------------------
  std::vector<N64TranscodedSample> samples;                 // parallel to the program uses, when built
  std::vector<codec::akao::SourceInstrument> instrumentRows; // the Instrument pane's rows (docs/150)
  std::vector<int> programArtIds;  // parallel to bank.articulations: the source use index, -1 = none
  akseq::edit::NoteVelocities velocities;  // per-note velocity table (native velocity lane)
  // THE SOURCE'S NOTE POOL (docs/200 §200.9, docs/166 §5): the game's audio spec sizes the note pool the sequence
  // players allocate from - OoT/MM's is 24 (session_config.c, `gAudioSpecs[0]`: "32000 Hz, 1 tick-set, 24 notes, 4
  // players"). The N64 renderer's own default is 16, so an OoT song rendered there has eight fewer voices than the
  // game and steals notes the source would have released into a free one - the user's "notes are getting prematurely
  // cut off instead of using virtual channels". This carries the source's number so the renderer can be sized by it;
  // 16 stays for a source whose spec is not cited here (SM64).
  int notePoolSize = 16;
  // THE SOURCE'S NOTE-ALLOCATION PRIORITIES (2026-12-18, docs/200 §200.17). Each point is a channel's
  // `notePriority` (sounding) and `someOtherPriority` (released/decaying, the OoT driver's default 1) from
  // its tick on: `notepri`/`notepri` low nibble + `setnotepriority` for the first, the high nibble for the
  // second (decomp seqplayer.c AudioSeq_SetChannelPriorities). `modelTrackChannel` maps every model track
  // back to its source channel so the hub priority lane can be filled per track.
  struct PriorityPoint {
    std::int32_t tick = 0;
    int channel = 0;
    int priority = 3;
    int releasePriority = 1;
  };
  std::vector<PriorityPoint> priorityTimeline;
  std::vector<int> modelTrackChannel;  // parallel to sequence.tracks; -1 = no source channel
  // THE N64 VIBRATO / PITCH-LFO FAMILY (docs/245) is carried as the canonical model's own
  // 0xB4 Vibrato {delay operand, rate operand, shape} + 0xB5 VibratoDepth {depth byte} CONTROL events on
  // every track the source channel became. The operands are the SOURCE's own N64 bytes (vibdelay/vibfreq/
  // vibdepth values); the hub projection recognises an `n64` source and applies the N64 rate/depth law
  // (akao_projection.cpp), so the 0xB4/0xB5 events stay editable in the sequencer's Vibrato tab.
  // Shape 0 = the OoT/MM sine, shape 1 = the SM64 folded triangle.
  // THE SOURCE'S VELOCITY-TO-GAIN LAW (2026-12-18, docs/200 §200.18): EAD AudioSeq (SM64/OoT/MM) squares
  // the normalized velocity, `velocitySquare = (vel/127)^2` (docs/166 §4.6, docs/165 §7.2); Conker's compact
  // engine is linear. Carried on the hub so the engine applies the right curve while HubNote::velocity stays
  // the musical 0..1 velocity for exports.
  bool velocitySquared = false;
  // CONKER'S EFFECT USAGE (2026-11-28): the per-track volume/pan/reverb-send/surround/filter state the Effects
  // tab's Conker page shows, and the site counts the report prints. Null for every other family (the EAL
  // imports carry their effect state INSIDE the model as AKAO events). Shared because the shell hands it on
  // while the imported value is moved through the adoption funnel.
  std::shared_ptr<const ConkerFxUsage> conkerFx;
  // THE COMPACT SEQUENCE'S LOOPS (GoldenEye 007): the song loop `expandConkerLoops` found and what it unrolled
  // or replaced to get there. Default-constructed for every import that does not run the expansion.
  ConkerLoopFacts compactLoops;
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
// THE PROGRAM BAKE PLAN, shared by the set import and by callers that build a bank BEFORE mapping (the
// sound-effect engine rows: n64_sfx.cpp). The set import fills it from the bank build; the sfx engine path
// fills the same shape from its own build so a delay-0 note can take its gate from the resolved sample
// (docs/166 §4.6) and the 0xA1 ProgramChanges bake during the map instead of a post-pass.
struct N64ProgramBakePlan {
  std::vector<N64ProgramUseSite> sites;
  std::vector<int> modelProgram;               // the 0xA1 operand per use (N64BankBuild::modelProgram)
  std::map<int, double> sampleSeconds;         // model program -> the row's PCM seconds at its PLAYBACK rate
  [[nodiscard]] bool active() const noexcept { return !modelProgram.empty(); }
};

// Fill `sampleSeconds` from a bank build's transcoded samples: the delay-0 note's gate law needs the
// resolved sample's PCM length (docs/166 §4.6). The length is `pcmSamples` divided by the articulation's
// `storedRateHz` - the rate the model consumes the row at key 39 (encoded rate x the TunedSample tuning,
// docs/167 §167.5.4), NOT the 32000 Hz storage base: a 0.5-tuning row sounds for twice its frames/32000.
// Callers that build their own bank (the sound-effect engine rows) use this exactly like the set import does.
void fillBakeSampleSeconds(const N64BankBuild& build, N64ProgramBakePlan& bake);

[[nodiscard]] Result<N64Import> importN64SequenceOnly(const MmlSequence& mml, const MmlAbi& abi,
                                                      const N64ImportOptions& options = {},
                                                      const N64ProgramBakePlan* bake = nullptr);

// THE FULL SET-IMAGE IMPORT (docs/168 N1c/N4a; docs/167 §167.2.7's `importN64Set`).
//
// Takes a built or parsed `N64SetImage` (n64_set.h) and does the whole pipeline: sequence selection by
// `options.sequenceIndex` -> ABI resolution (see the header's ABI DETECTION rule) -> `decodeMmlSequence` with
// that ABI row -> the canonical mapper (the same code `importN64SequenceOnly` uses) -> the bank path for the
// resolved model (SM64: built; Zelda64: parsed + attempted, degraded with a named line until N2 lands).
// `result.gameName` is the set's own `sourceName`, `versionText` the ABI, and `stats.decode` the walker's
// census merged with the mapping and bank tallies.
//
// Refusals (a named `Result` error, no half-import):
//   * the set carries no bytes / no Sequence blob                -> CorruptHeader / NoSequence
//   * `options.sequenceIndex` outside the set's Sequence blobs   -> UnsupportedValue
//   * no ABI can be resolved (no hint, no descriptors)            -> UnsupportedValue, naming the fix
//   * the ABI claim contradicts the descriptor tables' shape      -> UnsupportedValue / CorruptHeader
//   * a corrupt AudioTables descriptor payload when it is needed  -> the payload parser's named code
//   * the sequence does not decode with the resolved ABI          -> the walker's named code, offset kept
// Bank-path faults are NOT refusals: they come back as a degraded VALUE with the model intact and the reason
// in the report (`hasBank == false`), because the sequence half is real either way.
[[nodiscard]] Result<N64Import> importN64Set(const N64SetImage& set,
                                             const N64ImportOptions& options = {});

// The same, from the set image's WIRE BYTES: runs `parseSetImage` first (the driver's `InputBytes::image`
// path). A malformed envelope is that parser's named refusal; nothing is guessed.
[[nodiscard]] Result<N64Import> importN64Set(std::span<const std::uint8_t> setImageBytes,
                                             const N64ImportOptions& options = {});

}  // namespace akseq::codec::n64
