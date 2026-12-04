// Akao Sequencer — Nintendo 64 "Audioseq" / Music Macro Language: the neutral decoder.
//
// WHAT THIS IS. `decodeMmlSequence` turns one MML sequence blob (the span an AudioTable entry / gMusicData
// entry / extracted set names) into a neutral, fully-linearised value: channels → layers → commands, with
// flow expanded, note fields resolved and the tempo map collected. It does NOT build the canonical
// `codec::akao::Sequence` model — that mapping lives in `n64_import.h`, the NDS split's own reason: the
// decoder is testable without a bank and the model mapping is one file when the target vocabulary changes
// (docs/121 §4.1, docs/167 §167.2.3).
//
// THE WALK LAW (each an acceptance item in docs/168 N1; the format laws are docs/165/166):
//   1. Time advances only on the delay/note commands, never by every command's argument; a note's number
//      is a gate, not an advance. One master tick grid per ABI (48 ticks/beat); each script has its own
//      clock, started at the tick at which it is spawned (a channel at its `startchannel`/`ldchan`, a layer
//      at its `setlayer`/`ldlayer`/`rldlayer`), so a channel's endTick is its spawn tick plus its delays.
//   2. Flow is expanded, not modelled: calls, jumps and loop passes are walked; the ABI's depth bound
//      (4) is enforced and a branch beyond it is reported and DROPPED, never hung. A loop count of 0 means
//      256 (u8 decrement); counted loops are unrolled up to `maxLoopPasses` and the excess is reported
//      and dropped. A backward `Jump` whose target was already visited is the song's loop back edge: the
//      Jump command is emitted (its `target` is the loop start) and that script's walk stops.
//      CONDITIONAL branches are recorded with their resolved `target` but never followed: the TR value
//      register is tick-local and data-dependent (docs/165 §4.6, docs/166 §4.1), so a static linearisation
//      cannot decide them; fall-through is the deterministic policy. `End` at depth 0 ends the script, at
//      depth > 0 it returns from the innermost call/loop frame.
//   3. The section selects the opcode table (sequence / channel / layer). Layer scripts are discovered by
//      walking the channel's own layer commands — not by assuming a fixed four-layer table. The channel's
//      `largeNotes` flag selects the layer note operand layout: SM64 and OoT/MM both start in short-note
//      mode and the corpus switches it on (`chan_largenoteson` / `noshort`); the table rows carry the
//      large-note layout and the walker switches to the short form on the flag (docs/165 §4.7,
//      docs/166 §4.5).
//   4. The stream length is supplied by the caller (the format has no length field); a read past `length`
//      is a refusal, never a silent clamp: inside the sequence script it is a `TooSmall` Result error;
//      inside a spawned channel/layer script it stops that script and is reported (a layer without
//      `layer_end` legitimately stops at EOF, docs/165 §4.1).
//   5. Totality: an unknown byte of KNOWN width is consumed and counted; an unknown width stops that
//      script and is named. No half-built value, no hang (the corpus census requires 0 unknowns on retail
//      data — docs/170 — so a count > 0 on vanilla data is a decoder defect, not a format property).
//      A byte that is the FIRST command of the sequence script and is not legal in the sequence section is
//      a named `UnsupportedValue` refusal with its offset (the wrong-ABI test, docs/168 N1 item 3).
//   6. Only a stream that cannot be decoded at all is a Result error (`TooSmall` for a truncation of the
//      sequence script, `UnsupportedValue` for a wrong-ABI first command / unknown ABI id, `TrackOutOfRange`
//      for a branch target outside `length`). Everything else — unknown bytes, dropped depth, unrolled
//      loops, self-modifying writes — is a VALUE whose stats and diagnostics count/report it.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/mml_abi.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// One decoded command. `offset` is the byte offset within the supplied stream (provenance / hex view);
// `tick` is the master tick at which it takes effect after the flow walk. `args` are raw, exact operand
// bytes: their interpretation belongs to the consumer. A masked-opcode row (`MmlOpRule::inlineMask`) carries
// its first operand in the opcode byte's low bits; `args` then holds only the operand bytes that follow, and
// the inline argument is recoverable as `opcode & inlineMask`. `argCount` is the true operand byte count even
// for the one 8-byte row (OoT CHAN `params`), whose tail beyond the 4-byte `args` array is not retained.
struct MmlCommand {
  std::uint32_t offset = 0;
  std::uint8_t opcode = 0;
  std::uint8_t argCount = 0;
  std::array<std::uint8_t, 4> args{};
  MmlCommandKind kind = MmlCommandKind::Unknown;
  std::int32_t tick = 0;
  std::uint8_t section = 0;  // kMmlSection* of the context the command was decoded in
  // Address-bearing commands (jump/call/branch/ldchan/rldchan/ldlayer/rldlayer): the resolved absolute byte
  // offset. Relative forms resolve `after-instruction + signed operand`.
  std::uint32_t target = 0;
  // Note-family commands only (docs/165 §6.3 / docs/166 §5.3); -1 / 0 otherwise.
  std::int32_t key = -1;         // absolute key after the script's transposition state
  std::int32_t gateTicks = 0;    // SOUNDING duration in ticks (gate fraction * delay / 256; = delay for the
                                 // gate-0 `notedv` form; 0 when the source carries no resolvable gate)
  std::int32_t velocity = -1;    // source velocity, or -1 when the form carries none
  // The command's primary decoded scalar operand where the consumer needs it resolved: the tick count of a
  // Delay/`ldelay`/`cdelay` command, the decoded `var` value of a var-operand row (note delay, portamento
  // time, short-note default), 0 otherwise. The raw bytes remain in `args`; `value` saves the consumer the
  // per-ABI `var` decode. Appended field: it does not change any existing field's meaning.
  std::int32_t value = 0;
};

struct MmlLayer {
  int index = 0;
  std::vector<MmlCommand> commands;  // flow-expanded: calls inlined, counted loops unrolled up to the limit
  std::int32_t endTick = 0;
  int unrollPasses = 0;  // loop passes expanded, for the report
  bool truncated = false;  // the event/loop limits stopped this layer; named in diagnostics
};

struct MmlChannel {
  int index = 0;  // 0..maxChannels-1
  bool present = false;
  std::string name;  // never invented: empty when the source has none
  std::vector<MmlLayer> layers;
  std::int32_t endTick = 0;
  int priority = 0;   // last NotePriority seen, for the import gap report
  int program = -1;   // last instrument select, for the bank use list
  int soundfont = -1; // last soundfont select (OoT/MM) or bank select (SM64)
  // CHANNEL-context commands in tick order (flow-expanded: calls inlined, counted loops unrolled, the
  // channel-state command at the tick it executes). Appended field: the import mapper reads it directly
  // instead of scanning layer lists, so volume/pan/bend/vibrato/instrument events keep their own section.
  std::vector<MmlCommand> commands;
};

// One tempo-map point. `tick` is master ticks, `bpm` the command's own BPM value.
struct MmlTempo {
  std::int32_t tick = 0;
  int bpm = 120;
};

struct MmlSequence {
  MmlAbiId abi = MmlAbiId::Unknown;
  std::vector<MmlChannel> channels;
  std::vector<MmlTempo> tempo;
  std::int32_t endTick = 0;  // the longest script's end (sequence or channel)
  // The song's loop span, when the sequence script ends on a top-level backward jump. -1 = no loop marker.
  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;
  // Deterministic English diagnostics (the driver-report convention, docs/84 §3): every refusal, clamp,
  // dropped branch, unknown byte and truncation is named here, in walk order.
  std::vector<std::string> diagnostics;
  // SEQUENCE-context commands in tick order (flow-expanded). Appended field: the sequence-level events the
  // import mapper needs (initial volume/mute, channel starts, sequence transposition/IO) keep their section.
  std::vector<MmlCommand> commands;
};

struct MmlDecodeOptions {
  std::uint32_t length = 0;          // REQUIRED: the stream is not self-delimiting
  int maxEventsPerChannel = 200000;  // per channel start (and the 4x global backstop); mirrors kMaxEventsPerTrack
  int maxLoopPasses = 64;            // a counted loop is unrolled up to this; more is reported
  bool expandCalls = true;           // false = leave Call commands (research mode only)
};

struct MmlDecodeStats {
  int commands = 0;
  int notes = 0;
  int callExpansions = 0;
  int loopPasses = 0;
  int jumpsFollowed = 0;
  int unknownCommands = 0;  // counted and reported; never a silent stop
  int truncatedReads = 0;
  int depthRefusals = 0;    // call/loop beyond the ABI's limit: reported, the branch is dropped
  // Appended fields (the import report's gap accounting needs them; see docs/167 §167.2.10 G7).
  int selfModifyingWrites = 0;  // writeseq/stseq/storeptrtoseq: the stream patches its own data
  int suppressedNotes = 0;      // notes whose final key is >= 0x80: the format suppresses them
  int sampleDerivedNotes = 0;   // OoT/MM notes with delay 0: the duration comes from the sample, not the bytes
};

// THE DECODE. `stream` is the sequence blob at its own coordinate base; `length` bounds every read. A stream
// that cannot be decoded at all is a named Result error; a stream that decodes with unknowns is a VALUE
// whose stats count them (the corpus-totality rule, docs/121 §4.7).
[[nodiscard]] Result<MmlSequence> decodeMmlSequence(std::span<const std::uint8_t> stream, MmlAbiId abi,
                                                    const MmlDecodeOptions& options, MmlDecodeStats* stats);

}  // namespace akseq::codec::n64
