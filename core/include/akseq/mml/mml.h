// Akao Sequencer — MML: a bidirectional TEXT VIEW of the AKAO sequence model.
//
// =============================================================================
// What this is, in the user's words
// =============================================================================
//
//   "We'll be building MML from the loaded sequence data. We should treat the MML data as an
//    alternative to the sequencer tab (ie: everything that imported MML will update sequencer tab
//    data, and vice versa)."
//
// So there is ONE model (`codec::akao::Sequence`) and MML is a way of LOOKING at it and of EDITING
// it. This module holds both directions and nothing else: it has no state, no file I/O, and no
// opinion about what a song sounds like.
//
// MML IS AN OUTPUT FORMAT HERE, NOT A CONTAINER. `docs/13` §16.1 records that AKAO VERSION_1_0 has no
// MML in the file at all — the format is binary, 0x00-0x99 note bytes and 0xA0-0xFF opcodes — so a
// song can never be *read* as MML. The dialect below is BRR890's (his compiler source lives outside this
// checkout at `C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05\`, with his own handover document —
// see docs/20 §20.4), because that is the MML the user already works in and the text this project should be
// able to hand back to him.
//
// =============================================================================
// Provenance
// =============================================================================
//
// The token spellings are ported from `akao_mml.py::_decompile_ps1_track` (BRR890 v1.05), which is
// the PS1 EARLY AKAO decompiler. `rs3_commands.json` is Super Mario RPG/SaGa Frontier — a different
// note format, a 38-byte header, eight tracks and a wave/EDL allocator this project has no model
// for — and `ps1_l_commands.json` is described by the handover as "partial" and "not a finished
// late compiler". Both are out of scope; the handover's §7 "Early PS1 AKAO profile" and §5 "Common
// MML language" are the sections this module implements.
//
// The OPERAND WIDTHS are NOT taken from BRR890. They are `codec::akao`'s own table (`kOpTable`,
// VGMTrans `AkaoTrack::readEvent`), because the round trip is against OUR model and a second,
// disagreeing copy of the width table is exactly the kind of drift this project keeps paying for.
//
// =============================================================================
// WHERE BRR890 AND THIS PROJECT DISAGREE — recorded, not papered over
// =============================================================================
//
// The handover was written against a different decoder, and four of its operand readings differ
// from the one VGMTrans and gate G2 pin for us. Every one is a place where guessing would have
// produced text that looks right and round-trips wrongly, so each is resolved in favour of **our
// model** and listed here:
//
//   * 0xA2 NextNoteLength — our decoder: ONE operand (VGMTrans `EVENT_ONE_TIME_DURATION` reads a
//     single `delta_time`). BRR890: TWO, because `_emit_length_override` writes `A2 ticks note` and
//     its decompiler reads the note byte as A2's second operand. Both readings consume the same
//     three bytes; only the SPLIT differs. This matters a lot — 0xA2 occurs 2672 times across the
//     90 FF7 songs — so no merged `c=48` form is invented here. 0xA2 is emitted as a raw byte token
//     (`$A2 48`) and the next note keeps its own byte and its own length code.
//   * 0xEC DrumOn — our decoder: TWO operands, a signed 16-bit relative pointer to the drum table
//     (VGMTrans `EVENT_DRUM_ON_V1`). BRR890's JSON says `args: none` while its decompiler consumes
//     three bytes: the handover contradicts itself. Not ported either way; raw (`$EC 12 00`).
//   * 0xD4/0xD5 — our decoder: PitchSideChainOn/Off. BRR890's JSON: `echo_on`/`echo_off`. Its §7
//     control list mentions neither. Raw.
//   * 0xDB — our decoder: PortamentoOff with NO operand (VGMTrans `EVENT_PORTAMENTO_OFF`). BRR890's
//     JSON lists it twice: `detune` (s8) and `portamento_off` (none); its decompiler emits the
//     no-operand form. Ours matches the decompiler, so the JSON's `detune` is the outlier.
//
// One more divergence, at the bit level, and this one was FIXED rather than documented: our decoder
// used to call 0x83 a TIE (a faithful port of VGMTrans `op_tie = note_byte >= 0x83`), while the
// arithmetic `opcode = pitchClass * 11 + lengthIndex` makes 0x83 pitch class 11 with length index 10
// (a `b`). BRR890's decompiler uses the arithmetic. So did the data: over all 245,107 note-range
// events in the 90 songs, length index 10 occurs for every pitch class except — under the old
// reading — pitch class 11, whose 0x83 count of 19 sits between its neighbours' 22 and 42; and the
// 0x83 events visible in detail are chromatic steps (`C#5 C5 B4 A#4` in 115 Oppressed People,
// `A#5 B5 C6 C#6` in 402 Weapon Raid) that the tie reading deletes. The boundary in `akao_seq.cpp`
// is now 0x84, the evidence is recorded there, and the model and the text below now agree that
// `b48` is a b. This module emitted the arithmetic class either way, which is what kept the round
// trip honest through the change.
//
// =============================================================================
// WHY THE VOLUME/EXPRESSION SWAP IS NOT PORTED
// =============================================================================
//
// BRR890's decompiler emits 0xA3 (the driver's Volume) as `%x` and 0xA8 (Expression) as `v` when it
// is producing FF7 workflow text, and its handover says plainly that this "output-only swap does NOT
// change compilation's v=A3/%x=A8 mapping, so a generic binary-identical round trip is not
// guaranteed". So for FF7 its own decompiler does not round-trip through its own compiler.
//
// This module emits `v` for 0xA3 and `%x` for 0xA8 — the reading BRR890's COMPILER uses — because
// that is the one that round-trips, and because text from this tab is meant to be handed to that
// compiler. A caller that wants the FF7-workflow spelling can swap the two tokens in the output; a
// caller that wants a round trip cannot.
//
// =============================================================================
// THE ROUND TRIP, AND WHAT IT DELIBERATELY REFUSES
// =============================================================================
//
// `fromMml` does not invent a byte layout. It writes the bytes the text determines at EXACTLY the
// offsets `shape`'s model says the events are at, checks each token against the event it claims to
// describe, and re-decodes. That is what makes the round trip checkable rather than hopeful:
//
//     seq -> toMml -> fromMml -> seq'   must satisfy  seq' == seq, byte for byte
//
// and since `shape`'s frame supplies every byte the model does not determine (the ~21% of each song
// the decoder's single-path walk does not reach — see `akao_encode.h`), the same call chain also
// re-encodes byte-identically through `encodePreservingSource`.
//
// A structural edit — adding or removing a token, or swapping one for a token of a different byte
// width — moves every byte after it, and the format addresses its own LOOP and JUMP destinations with
// 16-bit RELATIVE offsets (`0xEE`/`0xEF`/`0xF0`/`0xF1`) plus a relative drum pointer (`0xEC`).
// Relocating those is the compiler's job — BRR890 does it in `_patch_address_commands` from a
// compilation base address, which is also what `Sequence::vma` carries — and it is NOT done this
// round. So `fromMml` rejects a token whose byte WIDTH or COUNT disagrees with the event it would
// overwrite, with `Code::UnsupportedValue` and a detail naming the track, the token and the model
// byte.
//
// WITHIN that width, anything may change, and that is the editing surface: a note's pitch and its
// length both live in the one note byte, so `c4` -> `d8` is the same width and is accepted; so is
// `v100` -> `v42`, or one control opcode for another of the same width. The width is the whole
// safety argument — every later byte keeps its offset, so a track pointer, a `0xC9` count, a
// relative jump destination and a drum pointer all keep meaning what they meant.
//
// WHAT IT DOES NOT CARRY. The container header (serial id, byte size, BCD timestamp, track
// allocation mask, PPQN) is not music and is inherited from `shape`; only `#reverb N` — BRR890's own
// control line — is carried in the text and written back. A test that only round-trips this module
// would therefore not test those fields, and saying so is cheaper than implying otherwise.
//
// =============================================================================
// THE DIALECT
// =============================================================================
//
//   #MML 1                 required first line; the dialect version tag
//   { ... }                nested brace comment, anywhere (content-free)
//   // ... or ; ...        to end of line
//   #reverb N              the driver's global reverb preset, u16le in the header
//   #track N               begins track N, 1-based, ascending; every track appears
//
// Notes and timing (one byte each; pitch class and length index ride in the byte):
//   c c+ d d+ e f f+ g g+ a a+ b   note   (also c# for c+; `-` lowers: d- is c+)
//   ^  tie        r  rest
//   length suffix, exactly one of: 1 2 4 8 16 32 64 6 12 24 48
//   (index -> ticks is `codec::akao::deltaTimeTable()`: 192 96 48 24 12 6 3 32 16 8 4. The suffix
//   names are BRR890's `_ticks_to_mml_length`, which is a bijection over the eleven indices, so the
//   suffix is not a musical duration to be recomputed — it IS the byte.)
//
// Controls. One row per opcode; `eventToMml` is the only place a spelling lives, and the test pins
// every row. The parenthesised byte is the opcode and the number after it is the operand count.
//
//   @0xNN (A1,1)   @0xNN,D (A1,1 + F8,1)         @@0xNN,D (F2,1 + F8,1)
//   %end (A0,0)    o N (A5,1)     > (A6,0)      < (A7,0)
//   v N (A3,1)     %x N (A8,1)    %x A,B (A9,2)  p N (AA,1)    p A,B (AB,2)
//   %c N (AC,1)    %A N (AD,1)    %D N (AE,1)    %SL N (AF,1)  %D A,B (B0,2)
//   %SR N (B1,1)   %R N (B2,1)    %A (B3,0)      m A,B,C (B4,3)
//   m A,B,C,D (B4,3 + B5,1)       M N (B5,1)     m (B6,0)      %AM N (B7,1)
//   v A,B,C (B8,3) v A,B,C,D (B8,3 + B9,1)       V N (B9,1)    v (BA,0)
//   %SM N (BB,1)   %PL A,B (BC,2) p A,B,C (BC,2 + BD,1)        %PLD N (BD,1)
//   p (BE,0)       %RM N (BF,1)   %K N (C0,1 s)  %k N (C1,1 s) %r1 (C2,0)
//   %r0 (C3,0)     %n1 (C4,0)     %n1,N (C4,0 + AC,1)          %n0 (C5,0)
//   %f1 (C6,0)     %f0 (C7,0)     [ (C8,0)       ]N (C9,1)     ] (CA,0)
//   %reset (CB,0)  %s1 (CC,0)     %s0 (CD,0)     %N N (CE,1)   %NR N (CF,1)
//   %l1 (D0,0)     %l0 (D1,0)     %F N (D2,1)    %FR N (D3,1)  %P N (D8,1 s)
//   %p N (D9,1 s)  %po N (DA,1)   %po (DB,0)     M A,B (DD,2)  V A,B (DE,2)
//   P A,B (DF,2)   t N (E8,2 u16le)  t A,N (E9,3)  %rv0xW (EA,2, BIG endian)
//   %rv0xA,0xW (EB,3, BIG endian)                 %jump 0xT (EE,2)
//   %cpujump C,0xT (EF,3)         %branch C,0xT (F0,3)          %break C,0xT (F1,3)
//   @@0xNN (F2,1)  @- (F9,0)      %ts A,B (FD,2) %bar0xN (FE,2 u16le)
//
// `m A,B` (0xA4) is BRR890's pitch bend; `m A,B,C` (0xB4) is vibrato and `m A,B,C,D` the vibrato
// plus its depth (0xB4 then 0xB5) — the same merged-pair convenience its decompiler uses, and the
// dominant effect in this collection (docs/13 §10: `m96,1,6,10` on 1364 of 1458 vibrato events).
// `p`/`%PL`, `v`/`V`, `%n1` and `@`/`@@` follow the same rule: the arg count picks the opcode, the
// pairs are emitted only when the bytes really are adjacent. A standalone `0xF8` has no word in
// BRR890 either and stays raw, which the fixture census confirms (`0xF8` is only ever met behind a
// program change: 48 events, all merged).
//
// The jump family is the one place this module deliberately goes FURTHER than BRR890, which prints
// `|` for 0xF0/0xF1 and stops at 0xEE — losing both operands and making a binary round trip
// impossible. Here a branch prints its resolved ABSOLUTE destination (the model's own
// `Event::target`) and the parser recomputes the relative field, so the token is meaningful to a
// reader and the byte survives. `-s` marks a signed operand.
//
// RAW BYTES. `$XX` (two hex digits) introduces an opcode the dialect has no word for, followed by
// its operand bytes as decimal values. The raw form is total: whatever the reader meets, it can
// write. Its operand count is taken from the model event it lands on, so the token boundary is
// exact, and that is also what lets BRR890's `$F0 $78` hex-operand spelling still work.
//
// `$` IS THEREFORE NOT A NUMBER PREFIX for a word's arguments; use `0xNN`. BRR890 accepts `$78`
// there too, but `$` also opens a raw token, and `%s1` followed by `$A2` was read as the argument
// 0xA2 with the raw token disappearing — measured on 103 Mako Reactor by `tests/mml_roundtrip.cpp`,
// not hypothesised. The one spelling that needs `$` keeps it.
//
// WHAT IS NOT PORTED, stated rather than discovered later: `lN` default length (every note carries
// its own length suffix instead, which is stricter and unambiguous), dotted durations and their
// tie-splitting, `#A=` / `#name=` macros, `!` compile-stop, `%d1`/`%d0` percussion (see 0xEC
// above), BRR890's `/` loop-destination marker (a jump prints its destination instead), and the
// RS3 wave/EDL/`#DRUM` table language. None of them is needed for a PS1 round trip, and each would
// need its own evidence rather than a guess.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace akseq::mml {

using base::Code;
using base::Error;
using base::Result;
using codec::akao::Event;
using codec::akao::Sequence;

// The dialect version tag every document begins with. A future change to the dialect bumps this so
// old text is rejected instead of silently misread.
inline constexpr std::string_view kDialectTag = "#MML 1";

// Where one printed token sits in the document `toMml` returned, and the tick range it covers.
//
// The range is `[startTick, endTick)`, and it is NOT a strict tiling between consecutive tokens: a
// token's range runs to the next token whose tick is STRICTLY LATER, so several tokens that share a
// tick have the SAME range and deliberately overlap. A track opens with `o4` and its first note both
// at tick 0, and a `%x` or a `p` usually sits at the same tick as the note it colours; ending a range
// at "the next token" would make the first of such a group zero-length and light nothing for it.
//
// The consequence a caller must expect: **more than one token per track can contain a given tick**,
// and a view that highlights "the token under the playhead" should highlight the whole simultaneous
// group. Measured on the FF7 set, that is 1,143 such overlaps in *101 The Prelude* and 3,486 in
// *417 World Crisis* — so it is the normal case, not an edge case. Every track's LAST token runs to
// `Track::endTick`, so the union of a track's ranges covers the whole song.
//
// It is produced by the SAME pass that builds the text - `toMml` writes both - so there is no second
// source of truth for where a token is, and a change to the wrapping or to a spelling cannot move the
// text without moving the span with it.
struct MmlTokenSpan {
  int track = 0;             // 0-based, so a caller can tell a track boundary from a tick break
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;  // exclusive
  std::size_t begin = 0;     // byte offset of the token's first character in the document
  std::size_t end = 0;       // one past its last character
};

// Render the whole sequence: the tag, a content-free brace comment describing the header, `#reverb`
// when the sequence has one, and one `#track N` block per track.
//
// When `spans` is non-null it receives one `MmlTokenSpan` per printed token, in document order, with
// offsets into the returned string - which is what lets a view highlight the token under the
// playhead without parsing the text again or keeping its own copy of the layout. Passages with no
// tokens (the tag, the brace comment, the `#reverb` and `#track` lines) produce no spans.
[[nodiscard]] std::string toMml(const Sequence& seq, std::vector<MmlTokenSpan>* spans = nullptr);

// Render one track's token stream, without the `#track` line. Exposed so a test can diff a single
// track and so a future UI can show a track in isolation.
[[nodiscard]] std::string trackToMml(const Sequence& seq, std::size_t track);

// The text for exactly one event (or, for the merged pairs, for the event and its partner when the
// partner is the one the pair is defined on). Out of range is an empty string, not a throw.
[[nodiscard]] std::string eventToMml(const Sequence& seq, std::size_t track, std::size_t event);

// Parse `text` over `shape`'s own byte frame.
//
// `image` is the flattened program `shape` was decoded from and `shape.offset` indexes it — the same
// frame `edit::exportSong` takes. The returned sequence is expressed in that same frame
// (`Sequence::offset` and every event offset mean what they meant in `shape`), so it can be handed
// straight to `codec::akao::encodePreservingSource` or to the editor.
//
// Errors, all `Code::UnsupportedValue` unless the bytes themselves are wrong:
//   * no `#MML 1` tag, a malformed token, an unknown opcode word, a bad number;
//   * a token that does not describe the event it lands on: a different opcode, a different operand
//     count, or a total width that would move the next event. This is the structural edit the module
//     refuses to guess at (see the header note);
//   * a missing or extra `#track`, or a track whose token count differs from its event count;
//   * the byte frame is not big enough for `shape`.
[[nodiscard]] Result<Sequence> fromMml(std::string_view text, const Sequence& shape,
                                       std::span<const std::uint8_t> image);

// The eleven length suffixes, indexed by `opcode % 11`. `lengthTokens()[i]` is the suffix a note
// byte with length index `i` is spelled with, and the table is a bijection so the reverse lookup in
// the parser has exactly one answer.
[[nodiscard]] std::span<const std::string_view> lengthTokens() noexcept;

// The pitch-class word for `opcode / 11`: 0..11 are `c c+ d d+ e f f+ g g+ a a+ b`, 12 is `^` (tie),
// 13 is `r` (rest). Out of range returns `"r"`, never null.
[[nodiscard]] const char* pitchToken(int pitchClass) noexcept;

}  // namespace akseq::mml
