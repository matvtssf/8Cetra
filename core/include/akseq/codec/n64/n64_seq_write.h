// Akao Sequencer — N64 MML/Audioseq sequence WRITER (canonical model -> `.m64`/`.aseq` bytes).
//
// WHAT THIS IS. The output-side half of the N64 input family: it compiles the canonical FF7-shaped
// `codec::akao::Sequence` back into a Nintendo 64 "Audioseq"/Music Macro Language byte stream for one ABI
// (SM64, OoT, MM). It is the core of O2 in docs/168 §168.11.4 and the implementation of the export story in
// docs/167 §167.10.
//
// WHAT IT DOES NOT PROMISE. Byte-identical re-encoding of an EDITED document is not claimed and must not be
// promised: the MML stream has no length field, its start/layer operands are absolute offsets, its note
// operands are packed gates and velocities, and the source compiler's choices are not in the model
// (docs/167 §167.10). This writer produces a **new valid stream** whose acceptance is
//
//     write -> decode with the N1 parser -> compare the MODEL (ticks, keys, durations, tempo map, controls)
//
// never a byte comparison. The one byte-exact promise the family has is `passthroughAnchor()` below: an
// unedited document exports the caller's original sequence bytes verbatim, after the helper has verified
// them.
//
// HOW THE OPCODES ARE CHOSEN. Not from a literal table in this file: every command is found by reverse lookup
// of its `MmlCommandKind` (or, for notes, its `MmlNoteForm`) in the ABI tables from `mml_abi.h`
// (`mmlAbi(abi)->sequenceRules/channelRules/layerRules`, or an explicit `MmlAbi` for tests). A construct the
// target ABI's table has no row for is a **named refusal** when it is structurally required (End, Delay, a
// note form, channel/layer start, tempo, InitChannels) and a **counted, named drop** when it is an effect
// (the report always says how many of what, never silence). That is the whole purpose of the kind
// vocabulary: this file contains no N64 opcode byte.
//
// THE ONE-LAYER-PER-TRACK SHAPE. The canonical model is a list of monophonic tracks; an MML stream is a
// sequence script that starts channels, each channel script that starts layers, each layer script that plays
// notes. The writer maps **track i -> channel i -> layer 0**, and splits each track's events by the context
// that can express them:
//
//   * sequence context: mute behavior / mute scale / master volume / tempo map / InitChannels / one
//     LoadChannel per track / the end-of-song Delay + End;
//   * channel context: program changes, volume, expression, pan, bend (from the model's pitch-slide events,
//     as a documented approximation), vibrato rate/delay/depth, reverb on/off, loop markers and the Delays
//     between them;
//   * layer context: the note commands (with the model's sounding length folded into the ABI's gate
//     operand or the full-length note form), rests as `Delays`, legato/nolegato, loop markers, a base
//     transposition that places every note in the ABI's 6-bit inline pitch space, and the layer End.
//
// The three scripts run on independent clocks, which is why the split is by context rather than one linear
// stream; every emitted command is preceded by the Delay that reaches its model tick. Sections are laid out
// `[sequence][channel 0][layer 0][channel 1][layer 1]...`, and the two kinds of address (a channel start in
// the sequence script, a layer start in a channel script) are patched after the sizes are known. The stream
// is deterministic: the same model + ABI + options always produce the same bytes.
//
// This module is a pure function of the model plus options: no file I/O, no UI, no globals (docs/83 §2).
// `MmlAbi` is data, so a test can build a synthetic ABI and exercise the writer without the game tables;
// once the parser's N1 increment lands the real tables, the same code path validates against them.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/n64/mml_abi.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// =============================================================================
// What the writer needs to know besides the model
// =============================================================================
struct N64WriteOptions {
  // ---- sequence preamble (the corpus convention; docs/165 §0 fact 3's `D3 60 D5 00 DB 7F DD 78 D7 03`)
  // The mute behaviour byte the games' own sequences open with. 0x60 is what SM64's corpus uses; OoT
  // sequences are all `0xD3 ...` too (docs/166 §1). The writer never invents a value silently: these three
  // are the caller's declared preamble and appear in the report.
  std::uint8_t muteBehavior = 0x60;
  std::uint8_t muteScale = 0x00;
  bool emitMasterVolume = true;
  std::uint8_t masterVolume = 127;
  // Used when the model carries no Tempo event at all (clamped to the ABI's u8 BPM operand).
  int defaultTempoBpm = 120;

  // ---- note fields
  // The canonical model has no per-note velocity (the imports bake it into 0xA8 Expression, docs/167 G1).
  // When this is true, an Expression event at exactly a note's tick is CONSUMED into that note's velocity
  // operand (inverse of the squared bake law: velocity = round(127 * sqrt(expression/127))) and is not
  // emitted as a channel command. An expression event anywhere else is emitted as the ABI's volume-scale
  // command. Set false to write every expression as a channel command and every note at
  // `defaultVelocity`.
  bool deriveVelocityFromExpression = true;
  std::uint8_t defaultVelocity = 127;

  // Model 0xA1 ProgramChange operand -> the source bank's instrument id. Empty = identity (the operand is
  // written verbatim; the report says so). This exists because an imported N64 song's model program numbers
  // are the transcode bank's articulation indices, not the source's own instrument ids (docs/167 §167.5.3);
  // the O2 driver fills this from the import's source-identity table.
  std::span<const int> programToSourceInstrument{};

  // The model's 0xA4 PitchSlide events carry (length, signed semitones). The ABIs' bend command is a static
  // frequency-scale multiplier, so a slide can only be written as a *cumulative static bend*
  // (bend = round(127 * cumulativeSemitones / 12)) with its ramp time dropped: a documented approximation,
  // counted per event. Set false to drop slides outright instead.
  bool slidesAsBend = true;

  // Tracks beyond the target's channel count are a hard refusal (never silently dropped): a wrong-length
  // export is worse than a refusal. 0 = the ABI's own `maxChannels`.
  int maxChannels = 0;
  // The stream's address space is u16 (docs/165 §5.3 / docs/166 §4.2); a longer stream is refused, never
  // truncated. Also caps the allocation a malformed model can cause.
  std::uint32_t maxBytes = 0xFFFFu;

  // TEST-ONLY DELIBERATE-BREAK KNOB — COMPILED OUT OF THE PRODUCT BUILD. `AKSEQ_N64_WRITE_FAULTS` is a
  // build-time switch for a deliberate-break build: it adds an injector that makes the writer produce a
  // *wrong* stream so the acceptance checks can prove they detect each writer-bug class (docs/168 §168.11.4).
  // It is OFF by default and must never be defined for a product build, and `enum`/field are compiled only
  // when the *writer translation unit* is built with it too (the struct must have the same layout on both
  // sides of the call). `n64WriteFaultInjectionAvailable()` reports which build the caller is linked against.
#ifdef AKSEQ_N64_WRITE_FAULTS
  enum class TestFault : std::uint8_t {
    None = 0,
    DropNoteGate,  // write every note in the full-length form: the gate/duration check must fail
    ShiftDelays,   // one extra tick before every note: the tick-span/note-tick checks must fail
    DropLastNote,  // omit the final note of each track: the note-count check must fail
  };
  TestFault testFault = TestFault::None;
#endif
};

// What the writer did, and every class it could not express. A count here is a sentence in the catalogue /
// export report; an empty stats struct with a non-empty model can only mean "nothing was dropped".
struct N64WriteStats {
  // structure
  int channels = 0;
  int layers = 0;
  int bytes = 0;
  int notes = 0;
  int tiesFolded = 0;
  int rests = 0;
  int loopPairs = 0;
  int sequenceEvents = 0;   // sequence-context commands emitted (preamble + tempo + starts + end)
  int channelEvents = 0;    // channel-context commands emitted
  int layerEvents = 0;      // layer-context commands emitted (notes, rests, legs, loops, end)
  int leadingSilenceTicks = 0;

  // carried
  int tempoEvents = 0;
  int programChanges = 0;
  int volumeEvents = 0;
  int expressionEvents = 0;      // carried as a channel command
  int velocityFromExpression = 0;
  int panEvents = 0;
  int bendEvents = 0;            // static bends written: 0xA4 slide sums (approximation) plus the model's
                                 // persistent 0xC0 Transpose / 0xD8 Tuning registers (the bend carry's
                                 // export side; beyond one octave a FreqScale command is written instead)
  int vibratoEvents = 0;
  int reverbEvents = 0;
  int legatoEvents = 0;
  int transposeFolded = 0;       // model octave/relative-transpose events already reflected in note keys
                                 // (an ABSOLUTE 0xC0 is not folded: it is pitch state, exported as a bend)
  int clampedGates = 0;
  int clampedTempo = 0;
  int clampedLoopCounts = 0;

  // counted drops by class (named in `diagnostics`, never silent)
  int droppedAdsrEvents = 0;        // 0xAD..0xB2,0xB7,0xBB,0xBF: the envelope is bank data
  int droppedTremoloEvents = 0;     // 0xB8..0xBA: neither ABI has a tremolo command
  int droppedFadeEvents = 0;        // 0xA9,0xAB,0xD9.. (fades) and reverb depth/fade
  int droppedJumpEvents = 0;        // 0xEE..0xF1: the output is linear
  int droppedDrumKitEvents = 0;     // 0xEC/0xED: the kit lives in the bank
  int droppedMeterEvents = 0;       // no MML meter command
  int droppedOverlayEvents = 0;     // FF7 overlay/alternate voice, model-only
  int droppedSlurEvents = 0;        // slur has no MML command (legato is a different mechanism)
  int droppedOtherControlEvents = 0;
  int droppedUnknownEvents = 0;
  int droppedChords = 0;            // two notes at one tick on a monophonic layer
  int droppedOverlappingNotes = 0;  // sounding length longer than the gap to the next layer event
  int droppedOutOfRangeNotes = 0;   // outside the ABI's 6-bit inline pitch space
  int droppedOrphanTies = 0;
  int droppedUnmatchedLoopMarkers = 0;
  int droppedLoopChannelEvents = 0; // channel events inside a loop span that the channel loop cannot repeat

  std::vector<std::string> diagnostics;
  void note(std::string text) { diagnostics.push_back(std::move(text)); }
};

// =============================================================================
// The write
// =============================================================================

// Compile the model into an MML stream for `abi`, resolving the ABI through `mmlAbi()`. Deterministic.
// Refusals are named, never fabricated bytes:
//   * UnsupportedValue — an ABI id the build does not know; a structurally required command the ABI's table
//     has no row for (the detail names the `MmlCommandKind` and the section); a track count above the ABI's
//     channel limit; a model whose tracks/events cannot be laid out (e.g. a note with no following event).
//   * EventLimit — the assembled stream does not fit the u16 address space (or `maxBytes`).
[[nodiscard]] Result<std::vector<std::uint8_t>> writeMmlSequence(const codec::akao::Sequence& sequence,
                                                                 MmlAbiId abi,
                                                                 const N64WriteOptions& options = {},
                                                                 N64WriteStats* stats = nullptr);

// The testable core: the same writer against an explicit ABI table. The game tables come from `mmlAbi()`;
// `tests/n64_write.cpp` builds a synthetic one so the writer can be proven before the parser increment fills
// the real tables (docs/168 §168.4). The writer's contract is identical either way.
[[nodiscard]] Result<std::vector<std::uint8_t>> writeMmlSequenceWithAbi(
    const codec::akao::Sequence& sequence, const MmlAbi& abi, const N64WriteOptions& options = {},
    N64WriteStats* stats = nullptr);

// =============================================================================
// O1 — the source-bytes passthrough anchor (the ONLY byte-exact promise, docs/167 §167.10)
// =============================================================================
//
// An unedited document keeps the source's sequence bytes as its native anchor. Exporting it means writing
// those bytes out again — but not blindly: the helper verifies what the caller knows about the anchor, so a
// corrupted or truncated anchor is refused by name instead of exported as a plausible-looking file.
struct N64AnchorOptions {
  // The length the import recorded for this sequence (the AudioTable/gMusicData entry's size). 0 = unknown.
  std::uint32_t expectedLength = 0;
  // FNV-1a 64 digest the caller recorded at import time (docs/167 §167.10's digest check, without pulling a
  // crypto dependency into core). 0 = unknown.
  std::uint64_t expectedFnv1a64 = 0;
  // When set and the ABI's tables are populated, the anchor's FIRST byte must be a command legal in the
  // sequence context (the family's prologue convention: every SM64/OoT sequence opens with mutebhv,
  // docs/166 §1). Unknown = skip the structural check.
  MmlAbiId abi = MmlAbiId::Unknown;
  // A malformed/oversized anchor is refused rather than copied (a 64 MB "anchor" is never a sequence).
  std::uint32_t maxBytes = 1u << 20;
};

// Verify `anchor` and return a copy of it. Refusals:
//   * UnsupportedValue — empty anchor; `maxBytes == 0`; an ABI the build does not know; with a populated ABI
//     table, a first byte that is not a legal sequence-context command.
//   * CorruptHeader — length differs from `expectedLength`; FNV-1a 64 differs from `expectedFnv1a64`.
// `detail`, when non-null, gets one sentence describing how far verification went (the O1 driver copies it
// into the export report; with the ABI tables still empty it says the structural check was unavailable).
[[nodiscard]] Result<std::vector<std::uint8_t>> passthroughAnchor(std::span<const std::uint8_t> anchor,
                                                                  const N64AnchorOptions& options = {},
                                                                  std::string* detail = nullptr);

// FNV-1a 64 over `bytes` — the digest `N64AnchorOptions::expectedFnv1a64` carries (deterministic, no
// platform endianness, no dependency).
[[nodiscard]] std::uint64_t mmlFnv1a64(std::span<const std::uint8_t> bytes) noexcept;

// True only when the writer translation unit was built with `AKSEQ_N64_WRITE_FAULTS`. Callers that compile
// with the macro must check this before setting a fault: a mixed build (test with the macro, library
// without) has no error path for that mismatch, so the capability query is where it is made visible.
[[nodiscard]] bool n64WriteFaultInjectionAvailable() noexcept;

}  // namespace akseq::codec::n64
