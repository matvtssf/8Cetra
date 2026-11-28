// Akao Sequencer — AKAO sequence encoder (Square PS1 sound driver, VERSION_1_0 / Final Fantasy 7).
//
// The inverse of `akao_seq.h`. Acceptance gate G2 (docs/04-verification-and-testing.md 4.2):
// for every song, decode the AKAO sequence to the canonical model and re-encode it; the sequence
// bytes must be identical to the original.
//
// =============================================================================
// How byte-exactness is achieved, and the one thing the model does not carry
// =============================================================================
//
// A VERSION_1_0 image is `0x10 + size` bytes. The decoder populates three determinate parts of it:
//
//   0x00 .. 0x03   "AKAO"                              literal
//   0x04 .. 0x0F   id, size, reverb, 6 BCD timestamp   Sequence fields
//   0x10 .. 0x13   track allocation bits               Sequence::trackBits
//   0x14 .. 0x17   the track pointer table             invertible from each Track::offset
//   0x18 .. len    the event stream                    each Event's opcode byte + `raw` operands,
//                                                      written at Event::offset
//
// Everything the decoder's walk reaches is therefore reproduced from the model alone, with no
// re-derivation of packed or signed operands: `Event` stores the opcode *byte* and the operand
// bytes exactly as read, and delta time is a function of the opcode byte, so timing rides along
// in that byte unchanged.
//
// **The decoder's walk is a single path, so it does not reach every byte.** Verified over the
// full FF7 fixture set (and reproducible with the numbers the gate prints): the walk accounts for
// about 78% of the event region; ~21% more is code that the format's own control-flow rules
// reach — computed branch destinations (`EE`/`EF`/`F0`/`F1`) and their fall-through — but that the
// traced path never visits, because the decoder follows one arm of each conditional branch and
// stops at the first already-visited address. The remainder is the per-track index table in
// `[0x18, first track start)`, which is not an event stream at all (e.g. 16 ascending 16-bit
// values, one per track).
//
// So a `Sequence` alone is **not** a complete description of the image, and no amount of encoder
// cleverness changes that: the missing bytes are simply not in the model. The honest options are
// to extend the model (decoder work) or to declare the gap. This encoder does the latter, and does
// it loudly:
//
//   * `encode()` reproduces the model and **fails** with `Code::CorruptHeader` naming the first
//     byte that no event claims. It never invents a byte and never reads the source image.
//   * `encodePreservingSource()` takes an explicit, caller-declared `SourceOverlay`: the exact byte
//     ranges that are known to be unclaimed. Those bytes are copied verbatim from the source frame,
//     everything else is still event-determined, and a range that overlaps an event is an error.
//     The caller must name the ranges, so a decoding regression cannot hide quietly: if the walk
//     stops reaching a byte it used to reach, that byte appears as unclaimed and the gate reports
//     it instead of absorbing it.
//   * `measure()` computes that overlay from the decoded model — no source needed — so the gate can
//     state exactly how much of each song came from events and how much was preserved verbatim.
//
// What this means for the project is stated plainly rather than buried: closing the ~21% is
// decoder work (follow every control-flow transfer, not one path), not encoder work. Until then
// the gate reports both numbers instead of claiming the model is complete.
//
// Provenance: the opcode table and operand widths are the decoder's, cited against VGMTrans
// `Akao/AkaoSeq.cpp` (zlib licence) and recorded in docs/02-formats-psf-akao.md 2.16.

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace akseq::codec::akao {

// A half-open byte range `[begin, end)` of the sequence.
struct ByteRange {
  std::uint32_t begin = 0;
  std::uint32_t end = 0;

  [[nodiscard]] std::size_t size() const noexcept { return end - begin; }
  [[nodiscard]] bool empty() const noexcept { return end <= begin; }
};

// The bytes no decoded event claims, which only the source image can supply.
//
// `ranges` are sequence-relative byte ranges. `source` is a span over the flattened image, and
// `sourceOffset` is where the sequence begins inside it (i.e. `Sequence::offset` for the frame the
// sequence was decoded from), so `source[sourceOffset + i]` is the original byte at image index
// `i`. Nothing outside the declared ranges is ever read.
struct SourceOverlay {
  std::span<const std::uint8_t> source{};
  std::size_t sourceOffset = 0;
  std::vector<ByteRange> ranges;

  // Every byte of the sequence that the event model accounts for, versus every byte that had to be
  // taken from the source. A gate reports both; a large second number is a model gap, not a pass.
  [[nodiscard]] std::size_t preservedBytes() const noexcept;
};

// What the encoder did, so a gate can assert the model is complete rather than that two buffers
// matched.
struct EncodeReport {
  std::size_t bytes = 0;            // length of the emitted sequence
  std::size_t headerBytes = 0;      // 0x14: signature, scalars, timestamp, track bits
  std::size_t pointerTableBytes = 0;
  std::size_t eventBytes = 0;       // distinct bytes claimed by at least one event
  std::size_t events = 0;
  std::size_t preservedBytes = 0;   // bytes supplied by the SourceOverlay
  std::size_t ambiguousBytes = 0;   // claimed by >1 event, all of which agreed on the value
  // EVENTS THE FORMAT CANNOT CARRY, DROPPED BY NAME (2026-11-28): the model's tracker-filter commands (`0xE1`
  // cutoff / `0xE2` resonance) are Impulse Tracker's vocabulary; AKAO has no per-voice filter and a real AKAO
  // file's `0xE1` is not one, so `encode` drops them instead of writing bytes the format does not define. A
  // Conker or IT document therefore exports without its filter, and this count says how much was dropped.
  std::size_t droppedFilterEvents = 0;

  // The model-completeness figure: 100 * eventBytes / (eventBytes + preservedBytes). 100 means the
  // decoded model alone determines the whole event region.
  [[nodiscard]] int eventCoveragePercent() const noexcept;
};

// A first-mismatch diff between an emitted sequence and the original bytes.
struct Diff {
  bool equal = true;
  std::size_t offset = 0;  // index of the first differing byte
  std::uint8_t expected = 0;
  std::uint8_t actual = 0;

  [[nodiscard]] bool ok() const noexcept { return equal; }
};

// Serialise a decoded sequence back to bytes, from the **model alone**.
//
// Fails with a structured error rather than guessing, when the model is not self-consistent:
//   CorruptHeader  - length/size disagreement, too few pointer bytes, an event (or its operands)
//                    outside the sequence, operandBytes > 3, a byte claimed by two events with
//                    disagreeing values ("event overlap"), or a byte no event claims ("uncovered")
//   EventLimit     - an implausible number of events
//
// The "uncovered" failure is the expected outcome for real FF7 data today, and the error detail
// names the first unclaimed byte. Use `measure()` then `encodePreservingSource()` to re-emit such
// a sequence byte-exactly while keeping the gap visible.
// GIVE A MODEL WITH NO BYTE IMAGE AN IMAGE, so it can be encoded at all.
//
// The NES import lands a model (docs/40): its events carry AKAO opcodes and their operands, but there is
// no source image, so `Sequence::size`, `Sequence::length`, every `Track::offset` and every
// `Event::offset` are zero — and `geometry()` refuses that with "size field (0) implies a length of 16,
// but the sequence records 0", which is exactly what `--export-psf` printed for every imported NES song.
// This lays the events out sequentially (one byte for the opcode plus `operandBytes`, the pointer table at
// the front) and converts the model's INDEX-valued loop bookkeeping (`Track::loopPoint`/`loopEnd`, and a
// Loop/Jump event's `target`) to the BYTE offsets the encoder and the player compare against.
void layoutImageLessSequence(Sequence& seq);

[[nodiscard]] Result<std::vector<std::uint8_t>> encode(const Sequence& seq,
                                                       EncodeReport* report = nullptr);

// Compute the overlay that `encode()` would report as uncovered: exactly the bytes of the event
// region that no decoded event claims, as maximal runs. Deterministic, and derived from the model
// alone — it never inspects the source bytes.
[[nodiscard]] Result<std::vector<ByteRange>> measure(const Sequence& seq);

// Serialise from the model plus the declared overlay: event bytes from the model, overlaid bytes
// copied verbatim from `overlay.source`. Byte-exact iff the model is correct and the overlay names
// exactly the unclaimed bytes.
//
// Rejects with `Code::CorruptHeader` an overlay that
//   * points outside the sequence, or outside the source frame (a wrong frame is a bug, not a
//     silently short copy);
//   * overlaps a byte that an event claims (an overlay must never overwrite decoded data, or a
//     decoding regression would be masked by the copy);
//   * has overlapping or non-ascending ranges.
[[nodiscard]] Result<std::vector<std::uint8_t>> encodePreservingSource(const Sequence& seq,
                                                                      const SourceOverlay& overlay,
                                                                      EncodeReport* report = nullptr);

// Gate G2's assertion, in one call: encode `seq` with `overlay` and compare the result with the
// `seq.length`-byte slice of the original image at `seq.offset`.
[[nodiscard]] Result<Diff> verifyEncode(const Sequence& seq, const SourceOverlay& overlay,
                                        std::span<const std::uint8_t> original);

// Invariants the encoder currently *carries* rather than derives, asserted so they cannot rot:
//   * every track pointer equals the relative pointer implied by the track's offset
//     (`track.offset - (0x14 + i*2 + 2)`), fits in 16 bits, and lands inside the sequence;
//   * each track's events are strictly increasing in offset by exactly 1 + operandBytes, i.e. the
//     track was walked contiguously with no holes between consecutive events.
//
// These are what make a future table-deriving encoder (and a "grow/shrink the sequence" editor)
// sound; today the encoder derives the table from the offsets, and this check is what stops that
// derivation from silently becoming an assumption.
[[nodiscard]] Result<bool> checkDerivable(const Sequence& seq);

}  // namespace akseq::codec::akao
