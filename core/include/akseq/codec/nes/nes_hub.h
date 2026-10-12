// Landing the NES decoders' output in the EXISTING document model — docs/40 §3's first hub
// commitment: "the NES decoders land in the model — never a bespoke NES structure, never directly
// into target-driver opcodes".
//
// =============================================================================
// WHAT "THE MODEL" IS, AND WHAT LANDS WHERE
// =============================================================================
//
// The model is `akseq::codec::akao::Sequence`/`Track`/`Event` (akao_seq.h): the one FF7 already
// decodes into and re-encodes from byte-exactly, so it is D8's canonical score rather than a new
// invention (docs/40 §3: the master format is GROWN, not built).
//
// An NES source cannot fill it the way an AKAO file does, and the two differences are made explicit
// rather than papered over:
//
//   * **The opcode is the SOURCE byte.** `Event::opcode` is an AKAO opcode for an AKAO sequence, and
//     consumers switch on it. A landed NES event carries the 2A03 stream byte instead (the D8
//     source blob) with the canonical `Category` as its classification, and the sequence is marked
//     `SourceDriver::Nes` so the distinction is checkable rather than conventional.
//   * **Ticks are master ticks.** One NES tick is two master ticks at PPQN 48 (docs/39 §1: a NES
//     whole note is 96 ticks, an AKAO whole note 192). The source tick law is recorded in the
//     sequence's diagnostics, because the master stores ticks and the law that produced them
//     (docs/40 §3 item 7).
//
// EVERYTHING THE SOURCE SAYS IS KEPT, including the facts the master has to carry differently:
//
//   * FF1's tempo is **per channel** (docs/36 §3) and the model's events are per track, so each
//     track gets its own `Category::Tempo` events and nothing is narrowed — the tally counts them.
//   * The instrument (`$E0-$EF` envelope pattern + `$F8` speed) becomes a `Category::Control`
//     event carrying the source's own pattern/speed values.
//   * Loops land as the model's own loop vocabulary — `Category::Loop` `LoopStart` at the body's
//     first event and `LoopUntil` at its end, whose `operand` is the NORMALIZED play count and
//     whose `target` is the index of that `LoopStart` — and FF1's `$D0` (unbounded) as a
//     `Category::Jump` `LoopForever` onto the same index. This is the "loops as edges" requirement
//     (docs/40 §3 item 4), expressed in the model instead of beside it.
//   * `$D0`'s plays are normalized: the source's `n` means `n+1` plays (docs/36 §2.3).

#pragma once

#include "akseq/base/debug_env.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_ff1.h"
#include "akseq/codec/nes/nes_ff2.h"
#include "akseq/codec/nes/nes_ff3.h"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace akseq::codec::nes {

// The debug-env gate lives in `akseq/base/debug_env.h` (`akseq::base::debugEnvSet`) so every subsystem
// shares one warning-free implementation.
using akseq::base::debugEnvSet;

// One NES tick is two master ticks (docs/39 §1).
inline constexpr int kNesTicksToMaster = 2;

// THE FRAME LAW. The NES engines' envelopes are counted in FRAMES while the model counts master
// ticks, and a frame is a tempo-dependent number of ticks: `nesFrameTicks(bpm) = 2 * bpm / 150`, or
// exactly `kNesTicksToMaster` at the 150 BPM frame law. It is the same law `ff3EnvelopeStepTicks`
// (nes_ff3.h) applies to the volume envelopes, and it is here rather than in one landing because
// both the volume and the pitch envelopes of both games are frame-counted.
[[nodiscard]] double nesFrameTicks(double bpm) noexcept;

// `nesFrameTicks` rounded to whole master ticks, for an operand like `0xB4`'s delay that is an
// integer number of ticks.
[[nodiscard]] std::int32_t nesFrameTicksRounded(double bpm) noexcept;

// WHAT THE IMPORT LOST, COUNTED — docs/39 §7's tally contract. These are the numbers the import can
// be held to; a zero means the source expressed it and the master carries it.
struct NesImportTally {
  int tracks = 0;
  int absentChannels = 0;      // header pointers that were $FFFF: landed as empty tracks
  // THE FF2 CROSS-TRACK STOP/RESUME GAP, in ticks. `$FF` stops the WHOLE song on the hardware at the
  // first channel to reach it, and this import models it per track, so a non-zero value here is how far
  // the import plays past the point the hardware would have stopped. Zero means the channels agree and
  // the import is faithful by construction.
  std::int32_t crossTrackStopSpreadTicks = 0;
  int notes = 0;
  int rests = 0;
  int tiesFolded = 0;          // a tie EXTENDS its note (docs/37 §2.2), so the span carries it
  int tempoChanges = 0;
  int octaveChanges = 0;
  int instrumentChanges = 0;   // `$E0-$EF` patterns and `$F8` speeds (FF1), `$F6` timbres (FF2)
  int volumeChanges = 0;       // `$E1-$EF`
  int countableLoops = 0;      // `$D1-$D7` / `$F7-$FB`: loops with a play count
  int infiniteLoops = 0;       // `$D0` / a `$FE` that closed a cycle
  int loopPlays = 0;           // the summed normalized play counts
  int nopCommands = 0;         // `$F0-$F7` in FF1, which the driver itself ignores
  int buggedOctaveNotes = 0;   // notes under the `$DC-$DF` mask bug (the model keeps key = -1)
  int perTrackTempos = 0;      // tracks that carried their own tempo (FF1's normal case)
  int noiseFlags = 0;          // FF3: the noise on/off + period-code flag events (user design)
  int percussionEvents = 0;    // FF3: kick notes, which carry no pitch
  int sweptNotes = 0;          // FF3: `$F8` hardware-sweep commands
  // One line per fact that did not survive as such. Empty on a faithful landing.
  std::vector<std::string> losses;
};

struct NesHubSong {
  akseq::codec::akao::Sequence sequence;  // the document model
  NesImportTally tally;
  // THE ENVELOPE THE SOURCE CHANNEL ACTUALLY PLAYS, for the two channels whose volume is an envelope
  // rather than a sequence of events: the FF3 noise channel's own `$F5-$F7` selection (`envelope` is its
  // index into the driver's 33-entry table, -1 when it never selects one) and how long its notes run
  // (`spanTicks`, so a caller can turn the ASR runs into seconds and fit an ADSR). The kick has no
  // envelope command of its own, so its fields are always -1/0. See `adsrForFf3Envelope` (nes_ff3.h).
  int noiseEnvelope = -1;
  std::int32_t noiseSpanTicks = 0;
  // THE MID-SONG ADSR LOSS. One articulation carries one envelope, so when a channel selects several
  // `$F5-$F7` envelopes over the song only the winner's shape survives - and every note the channel spent
  // in a different one gets the wrong fade. `envelopesSeen` is how many it selected, `envelopeLossTicks`
  // the note time that is NOT covered by the winning envelope (so 0 means the choice was free).
  int envelopesSeen = 0;
  std::int32_t envelopeLossTicks = 0;
};

// Land a decoded FF1 song in the document model. Never fails: the decoder has already rejected the
// streams it cannot walk, and everything that survives the walk is expressible (the tally is what
// says how).
[[nodiscard]] NesHubSong ff1ToHub(const Ff1Song& song);

// The same landing for FF2 (docs/37): its tie extends the note it follows (so the note's span
// carries it and the tie is counted, not duplicated), its tempo is a real BPM (`$E0 tt`, BPM =
// 2 * tt), its instrument is an address pair (`$F6`), and its loops arm their counter BEFORE the
// body (`$F7 nn` / `$F8-$FB`), unlike FF1's trailing `$Dn`.
[[nodiscard]] NesHubSong ff2ToHub(const Ff2Song& song);

// The same landing for FF3 (docs/38): five channels, so the noise channel lands with the user's
// NOISE FLAG design (`Control` `NoiseOn`/`NoiseOff` carrying the period code, docs/40 §3 item 1) and
// the kick channel lands as a PERCUSSION voice (`Track::voiceKind`) whose notes are events with no
// pitch. Its two loop levels become nested edge pairs, and its `$FD` odd-pass break is its own edge
// kind, exactly as docs/39 §6.2 describes.
// `envelopes` are the driver's own ASR volume envelopes, decoded from bank $36 (nes_ff3.h). When they
// are supplied a track's `$F5-$F7` volume-envelope index is EXPANDED into `Volume` events; when they are
// not, the import behaves exactly as before (the index is carried and tallied). That default is what keeps
// this additive: no caller has to change, and nothing regresses if the table cannot be read.
//
// `pitchEnvelopes` are the driver's sixteen PITCH envelopes, `word[0x10]` at 36:9EAB (nes_ff3.h's
// `decodeFf3PitchEnvelopes`). `$F5-$F7`'s third operand selects one of them — that selection is FF3's
// vibrato — and when the table is supplied the arm event carries the decoded shape in
// `Event::vibrato`/`Event::hasVibrato` so the model → AKAO codec can emit `0xB4`. Null leaves every
// event as it was, which is the same additive contract the volume envelopes have.
[[nodiscard]] NesHubSong ff3ToHub(const Ff3Song& song,
                                  const std::vector<Ff3AsrEnvelope>* envelopes = nullptr,
                                  const std::vector<Ff3PitchEnvelope>* pitchEnvelopes = nullptr);

}  // namespace akseq::codec::nes
