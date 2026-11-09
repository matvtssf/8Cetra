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
//      is a gate, not an advance.
//   2. Flow is expanded, not modelled: calls, jumps and loop passes are walked; the ABI's depth bound
//      (4) is enforced and a branch beyond it is reported and DROPPED, never hung.
//   3. The section selects the opcode table (sequence / channel / layer). Layer scripts are discovered by
//      walking the channel's own layer commands — not by assuming a fixed four-layer table.
//   4. The stream length is supplied by the caller (the format has no length field); a read past `length`
//      is a refusal, never a silent clamp.
//   5. Totality: an unknown byte of KNOWN width is consumed and counted; an unknown width stops that
//      script and is named. No half-built value, no hang (the corpus census requires 0 unknowns on retail
//      data — docs/170 — so a count > 0 on vanilla data is a decoder defect, not a format property).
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
// `tick` is the master tick at which it takes effect after the flow walk. `args` are raw, exact bytes: their
// interpretation belongs to the consumer (and, for notes, to the fields beside them).
struct MmlCommand {
  std::uint32_t offset = 0;
  std::uint8_t opcode = 0;
  std::uint8_t argCount = 0;
  std::array<std::uint8_t, 4> args{};
  MmlCommandKind kind = MmlCommandKind::Unknown;
  std::int32_t tick = 0;
  std::uint8_t section = 0;  // kMmlSection* of the context the command was decoded in
  // Flow commands only: the destination byte offset, resolved against the sequence's own coordinate base.
  std::uint32_t target = 0;
  // Note-family commands only (docs/165 §6.3 / docs/166 §5.3); -1 / 0 otherwise.
  std::int32_t key = -1;         // absolute key after the script's transposition state
  std::int32_t gateTicks = 0;    // the command's own gate/length operand
  std::int32_t velocity = -1;    // source velocity, or -1 when the form carries none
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
  std::int32_t endTick = 0;  // the longest channel's end
  // Deterministic English diagnostics (the driver-report convention, docs/84 §3): every refusal, clamp,
  // dropped branch, unknown byte and truncation is named here, in walk order.
  std::vector<std::string> diagnostics;
};

struct MmlDecodeOptions {
  std::uint32_t length = 0;          // REQUIRED: the stream is not self-delimiting
  int maxEventsPerChannel = 200000;  // mirrors codec::akao::kMaxEventsPerTrack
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
};

// THE DECODE. `stream` is the sequence blob at its own coordinate base; `length` bounds every read. A stream
// that cannot be decoded at all is a named Result error; a stream that decodes with unknowns is a VALUE
// whose stats count them (the corpus-totality rule, docs/121 §4.7).
[[nodiscard]] Result<MmlSequence> decodeMmlSequence(std::span<const std::uint8_t> stream, MmlAbiId abi,
                                                    const MmlDecodeOptions& options, MmlDecodeStats* stats);

}  // namespace akseq::codec::n64
