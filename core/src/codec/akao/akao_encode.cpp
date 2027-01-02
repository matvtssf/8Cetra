// Akao Sequencer — AKAO VERSION_1_0 sequence encoder. Implements gate G2.
//
// The design and its limits are written out in the header (akao_encode.h). The short version:
// every byte the decoder reached is reproduced from the model alone (opcode byte + raw operands at
// the recorded offset, plus the header scalars and the pointer table derived from the track
// offsets); bytes the single-path walk did not reach are *not* in the model, so the encoder either
// names them as an error or copies them verbatim from an explicitly declared overlay — never
// silently.

#include "akseq/codec/akao/akao_encode.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <set>
#include <string>

namespace akseq::codec::akao {
namespace {

constexpr std::array<std::uint8_t, 4> kMagic{'A', 'K', 'A', 'O'};

// Sentinel the buffer is filled with before anything is written. It doubles as the coverage
// bookkeeping: any byte of the event region still holding it afterwards was claimed by no event.
constexpr std::uint8_t kUnclaimed = 0xFF;

std::string hex(std::uint32_t value, int width) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  std::string out(static_cast<std::size_t>(width), '0');
  for (int i = width - 1; i >= 0; --i) {
    out[static_cast<std::size_t>(i)] = kDigits[value & 0xF];
    value >>= 4;
  }
  return out;
}

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r{};
  r.error = Error{code, std::move(detail), offset};
  return r;
}

// Mark the byte ranges that any decoded event claims. Used by parse (validation) and by measure.
Result<std::vector<std::uint8_t>> claimedMask(const Sequence& seq, std::uint32_t length,
                                              std::uint32_t tableBytes) {
  std::vector<std::uint8_t> claimed(length, 0);
  for (std::size_t i = 0; i < seq.tracks.size(); ++i) {
    for (const Event& e : seq.tracks[i].events) {
      if (e.operandBytes > e.raw.size()) {
        return fail<std::vector<std::uint8_t>>(
            Code::CorruptHeader,
            "track " + std::to_string(i + 1) + ": event at 0x" + hex(e.offset, 6) + " records " +
                std::to_string(e.operandBytes) + " operand bytes; at most " +
                std::to_string(e.raw.size()) + " can be reproduced from `raw`",
            e.offset);
      }
      const std::uint32_t span = 1u + e.operandBytes;
      if (e.offset < kTrackPointerTable + tableBytes || e.offset >= length ||
          span > length - e.offset) {
        return fail<std::vector<std::uint8_t>>(
            Code::CorruptHeader,
            "track " + std::to_string(i + 1) + ": event at 0x" + hex(e.offset, 6) + " spans " +
                std::to_string(span) + " byte(s), outside the event region [0x" +
                hex(kTrackPointerTable + tableBytes, 6) + ", 0x" + hex(length, 6) + ")",
            e.offset);
      }
      for (std::uint32_t k = 0; k < span; ++k) claimed[e.offset + k] = 1;
    }
  }
  return Result<std::vector<std::uint8_t>>{std::move(claimed), Error{}};
}

// Geometry shared by every entry point. `tableBytes` is derived only after the track count and
// pointer-table bounds are known good.
struct Geometry {
  std::uint32_t length = 0;
  std::uint32_t tableBytes = 0;
  std::uint32_t eventFirst = 0;  // first byte events may occupy
  int trackCount = 0;
};

Result<Geometry> geometry(const Sequence& seq) {
  Geometry g;
  if (seq.length > 0x1000Full) {
    return fail<Geometry>(Code::CorruptHeader,
                          "the FF7 sequence block needs " + std::to_string(seq.length) +
                              " bytes, which exceeds VERSION_1_0's 16-bit size limit (65551 bytes)",
                          0x06);
  }
  const std::uint32_t length = 0x10u + static_cast<std::uint32_t>(seq.size);
  if (length != seq.length) {
    return fail<Geometry>(Code::CorruptHeader,
                          "size field (" + std::to_string(seq.size) + ") implies a length of " +
                              std::to_string(length) + ", but the sequence records " +
                              std::to_string(seq.length),
                          0x06);
  }
  g.trackCount = static_cast<int>(seq.tracks.size());
  if (g.trackCount <= 0 || g.trackCount > kMaxTracks) {
    return fail<Geometry>(Code::CorruptHeader,
                          "sequence has " + std::to_string(g.trackCount) + " track(s)", 0x10);
  }
  g.length = length;
  g.tableBytes = static_cast<std::uint32_t>(g.trackCount) * static_cast<std::uint32_t>(kTrackPointerSize);
  if (kTrackPointerTable + g.tableBytes > length) {
    return fail<Geometry>(Code::CorruptHeader,
                          "the track pointer table for " + std::to_string(g.trackCount) +
                              " track(s) runs past the " + std::to_string(length) +
                              "-byte sequence",
                          kTrackPointerTable);
  }
  g.eventFirst = kTrackPointerTable + g.tableBytes;
  return Result<Geometry>{g, Error{}};
}

// Turn an overlay into a slot -> byte map, so a double-covered byte cannot be resolved silently.
// `slots` is parallel to `seq`'s length. Overlay ranges must be ascending, disjoint and inside the
// event region, and may never touch a byte an event claims: an overlay that could overwrite decoded
// data would hide a decoding regression behind a copy.
Result<std::vector<std::uint8_t>> overlaySlots(const Geometry& g,
                                               const SourceOverlay& overlay,
                                               const std::vector<std::uint8_t>& claimed) {
  std::vector<std::uint8_t> fromOverlay(g.length, 0);
  std::uint32_t previousEnd = g.eventFirst;
  for (const ByteRange& range : overlay.ranges) {
    if (range.empty()) continue;
    if (range.begin < g.eventFirst || range.end > g.length) {
      return fail<std::vector<std::uint8_t>>(
          Code::CorruptHeader,
          "overlay range [0x" + hex(range.begin, 6) + ", 0x" + hex(range.end, 6) +
              ") is outside the event region [0x" + hex(g.eventFirst, 6) + ", 0x" +
              hex(g.length, 6) + ")",
          range.begin);
    }
    if (range.begin < previousEnd) {
      return fail<std::vector<std::uint8_t>>(
          Code::CorruptHeader,
          "overlay range [0x" + hex(range.begin, 6) + ", 0x" + hex(range.end, 6) +
              ") overlaps or precedes the previous range (which ended at 0x" + hex(previousEnd, 6) +
              ")",
          range.begin);
    }
    previousEnd = range.end;
    for (std::uint32_t i = range.begin; i < range.end; ++i) {
      if (claimed[i] != 0) {
        return fail<std::vector<std::uint8_t>>(
            Code::CorruptHeader,
            "overlay claims byte 0x" + hex(i, 6) + ", which a decoded event already determines; "
            "an overlay must not be able to overwrite decoded data",
            i);
      }
      fromOverlay[i] = 1;
    }
  }
  return Result<std::vector<std::uint8_t>>{std::move(fromOverlay), Error{}};
}

// The one place bytes are produced. `overlay` is null for the model-only encoder and non-null for
// the preserving one, where `fromOverlay` flags exactly the bytes that may be copied from it.
Result<std::vector<std::uint8_t>> emit(const Sequence& seq, const Geometry& g,
                                       const SourceOverlay* overlay,
                                       const std::vector<std::uint8_t>& fromOverlay,
                                       EncodeReport* report) {
  const std::uint32_t length = g.length;
  const std::uint32_t first = g.eventFirst;

  // An overlay must describe a source frame that can actually hold the sequence: a short frame
  // would otherwise turn into a silently short copy.
  if (overlay != nullptr) {
    if (overlay->sourceOffset > overlay->source.size() ||
        length > overlay->source.size() - overlay->sourceOffset) {
      return fail<std::vector<std::uint8_t>>(
          Code::TrackOutOfRange,
          "the source frame holds " + std::to_string(overlay->source.size()) +
              " byte(s) with the sequence at " + std::to_string(overlay->sourceOffset) +
              ", which cannot hold a " + std::to_string(length) + "-byte sequence",
          overlay->sourceOffset);
    }
  }

  std::vector<std::uint8_t> out(length, kUnclaimed);
  EncodeReport stats;

  // --- header: byte for byte from the model, timestamp never re-formatted ---
  std::memcpy(out.data(), kMagic.data(), kMagic.size());
  out[0x04] = static_cast<std::uint8_t>(seq.id & 0xFF);
  out[0x05] = static_cast<std::uint8_t>((seq.id >> 8) & 0xFF);
  out[0x06] = static_cast<std::uint8_t>(seq.size & 0xFF);
  out[0x07] = static_cast<std::uint8_t>((seq.size >> 8) & 0xFF);
  out[0x08] = static_cast<std::uint8_t>(seq.reverbType & 0xFF);
  out[0x09] = static_cast<std::uint8_t>((seq.reverbType >> 8) & 0xFF);
  std::memcpy(out.data() + 0x0A, seq.timestamp, sizeof(seq.timestamp));
  out[0x10] = static_cast<std::uint8_t>(seq.trackBits & 0xFF);
  out[0x11] = static_cast<std::uint8_t>((seq.trackBits >> 8) & 0xFF);
  out[0x12] = static_cast<std::uint8_t>((seq.trackBits >> 16) & 0xFF);
  out[0x13] = static_cast<std::uint8_t>((seq.trackBits >> 24) & 0xFF);
  stats.headerBytes = kHeaderSize;

  // --- pointer table, derived from the track offsets (and checked, not assumed) ---
  for (int i = 0; i < g.trackCount; ++i) {
    const std::uint32_t entry =
        kTrackPointerTable + static_cast<std::uint32_t>(i) * kTrackPointerSize;
    const std::uint32_t base = entry + static_cast<std::uint32_t>(kTrackPointerSize);
    const std::uint32_t offset = seq.tracks[static_cast<std::size_t>(i)].offset;
    if (offset < first || offset >= length) {
      return fail<std::vector<std::uint8_t>>(
          Code::CorruptHeader,
          "track " + std::to_string(i + 1) + " starts at 0x" + hex(offset, 6) +
              ", outside the event region [0x" + hex(first, 6) + ", 0x" + hex(length, 6) + ")",
          entry);
    }
    const std::uint32_t relative = offset - base;
    if (relative > 0xFFFFu) {
      return fail<std::vector<std::uint8_t>>(
          Code::CorruptHeader,
          "track " + std::to_string(i + 1) + " needs a 16-bit relative pointer but needs " +
              std::to_string(relative),
          entry);
    }
    out[entry] = static_cast<std::uint8_t>(relative & 0xFF);
    out[entry + 1] = static_cast<std::uint8_t>((relative >> 8) & 0xFF);
  }
  stats.pointerTableBytes = g.tableBytes;

  // --- event stream: opcode byte then `raw` operands, at the recorded offsets ---
  std::vector<std::uint32_t> owner(length, 0);  // 1 + index of the first event to claim each byte
  std::uint32_t eventNumber = 0;
  for (int i = 0; i < g.trackCount; ++i) {
    for (const Event& e : seq.tracks[static_cast<std::size_t>(i)].events) {
      // `emit` is the function that READS `raw` and WRITES `out`, so it validates the span itself
      // instead of trusting a sibling pass to have done it. `claimedMask` checks the operand count;
      // this loop did not, and with operandBytes = 4 the read of `raw[3]` ran one byte past a 3-byte
      // std::array. In Release that read whatever was adjacent and the encoder "rejected" the event
      // by luck; in Debug it tripped the /GS stack cookie and the process died with 0xC0000409 after
      // several minutes of work. A latent out-of-bounds read that only some builds detect is exactly
      // why gates have to be run in more than one configuration.
      if (e.operandBytes > e.raw.size()) {
        return fail<std::vector<std::uint8_t>>(
            Code::CorruptHeader,
            "track " + std::to_string(i + 1) + ": event at 0x" + hex(e.offset, 6) + " records " +
                std::to_string(e.operandBytes) + " operand bytes; at most " +
                std::to_string(e.raw.size()) + " can be reproduced from `raw`",
            e.offset);
      }
      const std::uint32_t span = 1u + e.operandBytes;
      // The same argument for the destination: an event that reaches past the end would index `out`
      // and `owner` out of range, which is a write, not just a read.
      if (e.offset > length || span > length - e.offset) {
        return fail<std::vector<std::uint8_t>>(
            Code::CorruptHeader,
            "track " + std::to_string(i + 1) + ": event at 0x" + hex(e.offset, 6) + " spans " +
                std::to_string(span) + " byte(s) past the sequence end at " +
                std::to_string(length),
            e.offset);
      }
      ++eventNumber;
      ++stats.events;
      for (std::uint32_t k = 0; k < span; ++k) {
        const std::uint32_t at = e.offset + k;
        const std::uint8_t value = (k == 0) ? e.opcode : e.raw[k - 1];
        if (owner[at] == 0) {
          owner[at] = eventNumber;
          out[at] = value;
          ++stats.eventBytes;
          continue;
        }
        // Two events cover this byte. The model only determines the output if they agree, and even
        // then the agreement is recorded: it means two tracks (or a loop body revisited by two
        // paths) land on one address, so an editor that rewrites one would silently move the other.
        if (out[at] != value) {
          return fail<std::vector<std::uint8_t>>(
              Code::CorruptHeader,
              "event overlap at 0x" + hex(at, 6) + ": event #" + std::to_string(owner[at]) +
                  " wrote 0x" + hex(out[at], 2) + " and event #" + std::to_string(eventNumber) +
                  " writes 0x" + hex(value, 2) + "; the model does not determine this byte",
              at);
        }
        ++stats.ambiguousBytes;
      }
    }
  }

  if (stats.events > kMaxEventsPerTrack * static_cast<std::size_t>(kMaxTracks)) {
    return fail<std::vector<std::uint8_t>>(
        Code::EventLimit, "sequence holds " + std::to_string(stats.events) + " events", 0);
  }

  // --- the uncovered bytes: preserved when declared, an error otherwise ---
  for (std::uint32_t at = first; at < length; ++at) {
    if (owner[at] != 0) continue;
    if (overlay != nullptr && fromOverlay[at] != 0) {
      out[at] = overlay->source[overlay->sourceOffset + at];
      ++stats.preservedBytes;
      continue;
    }
    // No honest way to supply this byte: it is not in the model, and inventing it (or quietly
    // absorbing it) is exactly what 02-formats 2.15 step 8 forbids.
    return fail<std::vector<std::uint8_t>>(
        Code::CorruptHeader,
        "byte 0x" + hex(at, 6) + " is claimed by no decoded event and covered by no overlay "
        "range; it is code the walk did not reach, and the encoder will not invent it",
        at);
  }

  stats.bytes = out.size();
  if (report != nullptr) *report = stats;
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

}  // namespace

std::size_t SourceOverlay::preservedBytes() const noexcept {
  std::size_t total = 0;
  for (const ByteRange& range : ranges) total += range.size();
  return total;
}

int EncodeReport::eventCoveragePercent() const noexcept {
  const std::size_t total = eventBytes + preservedBytes;
  if (total == 0) return 100;
  return static_cast<int>((100 * eventBytes) / total);
}

namespace {

// THE INITIAL-STATE CLUSTER ON TRACK 1.
//
// The block that used to live here only INJECTED FD + FE when track 1 carried neither, and never
// looked for the tempo on another track. That is exactly the lane-consolidated FF8/FF9 failure: the
// converted model can hold the tick-0 trio split across tracks, and the PSF player's early-format
// detector only scans track 1's first 128 bytes. The complete rule - move the tick-0 trio to the
// front of track 1, inject only what is genuinely missing, and leave an already-detectable sequence
// byte-identical - is `normaliseInitialStateBlock` at the end of the layout helpers below, where the
// walk can see all three events wherever they are.
//
// The historical measurement that put the first version of the block here is kept in that function's
// comment: `kickfix.minipsf` was rejected for missing meter/measure, `ff4_rb2.minipsf` and
// `normal_export` were DETECTED once the trio sat consecutively, and the FF1 NES import's
// `0xFE Measure` must carry TWO operand bytes (a one-operand version swallowed the next event's
// opcode - `psfinfo --disasm` read `0xD0 LegatoOn` back as `Measure measure 53249` = 0xD001).

}  // namespace

namespace {

// EVERY CONTROL EVENT NEEDS ITS OWN WAIT IN THE DELTA STREAM, AND THIS IS WHERE IT IS PUT.
//
// AKAO is a delta stream whose clock is advanced ONLY by the note/tie/rest byte families
// (akao_seq.cpp: `tick += delta` happens in the `op <= 0x99` branch and nowhere else). A control
// event carries no time of its own: the decoder walks `A3` and the tick does not move. So a model
// whose events sit at ticks 36, 38, 40, 43, 45 - which is exactly what the NES landing produces for
// FF3 song 42's decay (`vol-trace srcTick=36,38,40,43,45`, and the laid-out model carries those
// ticks field for field) - encodes to five `A3` bytes in a row, and `psfinfo --disasm` reads all
// five at tick 36. The model was right; the bytes carried no time.
//
// `0xA2 NextNoteLength` does NOT fix this. It reads as the natural "wait" instruction, and it is
// what the first version of this fix used, but it sets `oneTimeDeltaTime`, which is consumed by the
// next NOTE-LIKE byte. Measured with this decoder: `A3 40 A2 02 A3 30 <note>` decodes as
// `[A3 tick=0][A2 tick=0][A3 tick=0][note tick=0]` - the pending `2` is spent by the note, and the
// control still collapses. The real FF7 corpus says the same: of 15307 `0xA2` bytes, the 142 that
// are followed by a control opcode (`A2 0E CC` in 108 Lurking in the Darkness) leave the control at
// the SAME tick as the A2, while every `A2` that actually moves the clock is followed by a rest.
// Rest is the only filler that advances time without articulating a note.
//
// So a rest is emitted for every gap between an event's model tick and the tick the stream has
// reached. That is not padding; it is the model's own rests, written as the byte spans the format
// can express, and `restBytesToCover` proves the cover is exact rather than approximate.
//
// What this function deliberately does NOT do is invent a note split. A control landing INSIDE a
// sounding note would need a tie (the note's byte has to end at the control, and a tie extends the
// same voice), and that changes the note's articulation - the exact shape that produced the user's
// "rapid-fire repeating notation when it shouldn't be". It is not needed here: measured over FF3
// song 42's 6275 laid-out events (scratch/nes/model_timeline_check.py), zero controls land inside a
// note span and zero events sit behind the tick reached by the note spans before them, so every
// tick is reachable by filling gaps alone.
bool eventOwnsTime(const Event& event) noexcept {
  return event.category == Category::Note || event.category == Category::Tie ||
         event.category == Category::Rest;
}

// The note/tie/rest byte family for a duration-table index, and the span that byte writes.
struct DurationByte {
  std::uint8_t opcode = 0;
  std::int32_t ticks = 0;
};

// The byte family a span of `ticks` is written with. `deltaTimeTable()` is the format's own table,
// so the span this returns is a value the decoder will read back exactly.
std::vector<DurationByte> durationBytesFor(std::int32_t ticks, int family) {
  const auto table = deltaTimeTable();
  std::vector<DurationByte> bytes;
  int remaining = ticks;
  while (remaining > 0) {
    int best = -1;
    int bestTicks = 0;
    for (std::size_t i = 0; i < table.size(); ++i) {
      if (static_cast<int>(table[i]) <= remaining && static_cast<int>(table[i]) > bestTicks) {
        bestTicks = static_cast<int>(table[i]);
        best = static_cast<int>(i);
      }
    }
    if (best < 0) break;  // nothing in the table fits; the caller sees a short cover
    bytes.push_back(DurationByte{static_cast<std::uint8_t>(family + best), bestTicks});
    remaining -= bestTicks;
  }
  return bytes;
}

// `ticks` written as RESTS. The rest family is 0x8F..0x99 and its delta is `table[byte % 11]`.
std::vector<DurationByte> restBytesToCover(std::int32_t ticks) {
  return durationBytesFor(ticks, 0x8F);
}

// A rest that carries no time of its own is a rest the decoder reads as zero ticks, which is a
// silent no-op byte: better to fail loudly than to grow the sequence with bytes that do nothing.
std::int32_t spanOfOwnTime(const Event& event) noexcept {
  return event.deltaTime != 0 ? event.deltaTime : event.duration;
}

// IS THIS GAP WRITABLE? The delta table is `{192,96,48,24,12,6,3,32,16,8,4}` and a span is one or
// more of those bytes back to back, so the writable gap sizes are exactly the sums of table entries:
// every value except 1, 2 and 5 (verified by enumeration in
// scratch/nes/gap_reachability.py: unreachable gaps 1..79 are [1, 2, 5]). Zero is not a gap at all -
// two events on one tick is a legal cluster, and ordering is by stream position, not by tick.
bool gapIsWritable(std::int32_t gap) noexcept {
  return gap == 0 || (gap >= 3 && gap != 5);
}

std::int32_t nextWritableTick(std::int32_t want, std::int32_t previous) noexcept {
  std::int32_t tick = std::max(want, previous);
  while (!gapIsWritable(tick - previous)) ++tick;
  return tick;
}

// TWO EVENTS ON ONE TICK ARE ENCODABLE, AND THIS IS WHY THE ENCODER MUST NOT "FIX" THEM.
//
// The re-grid's job is to make the gaps between events WRITABLE, not to space them apart: a gap of 0
// is not a gap at all, and a same-tick run of controls is an ordinary model shape (two envelope writes
// on one frame, or a control and the note it opens). Returning false for 0 made `nextWritableTick`
// jump a same-tick event 6 ticks forward - measured here as a control at tick 24 landing on 30 - which
// re-spaced events the model had already placed and is exactly the "do not duplicate or re-space what
// the model spaced" rule the G2 gate asserts.
bool tickOrderIsWritable(std::int32_t gap) noexcept {
  return gap == 0 || gapIsWritable(gap);
}

// THE DELTA STREAM CANNOT WRITE EVERY GAP THE MODEL DESCRIBES, AND THIS IS THE SMALLEST REPAIR.
//
// The NES landing works in MASTER ticks, two per NES frame (`masterTick`, docs/39 1), and FF3's
// volume macro steps once per FRAME - so the model's decay is a run of `0xA3 Volume` events two ticks
// apart (36, 38, 40, 43, 45, ... measured on song 42). Two ticks is NOT a writable gap: the delta
// table has no 1, no 2 and no 5 (enumerated in scratch/nes/gap_reachability.py: the unreachable gaps
// are exactly 1, 2 and 5), so no arrangement of note, tie or rest bytes advances the clock by two.
//
// TWO THINGS ARE REPAIRED, AND NOTHING ELSE:
//   * an event BEHIND the tick the stream's own note/rest/tie bytes have reached - unencodable, so it
//     moves forward to the cursor;
//   * a gap of 1, 2 or 5 ticks, widened to 3, 3 or 6.
// Everything else is a PASS-THROUGH. That is deliberate and it is what the G2 gate asserts: when the
// MODEL already gives its controls writable, strictly increasing ticks, the encoder must carry them
// byte-exactly. The division of labour with `nes_to_akao.cpp` follows from it - the model inserts the
// TIE bytes that carry time inside a note, and this function inserts the REST bytes that carry time
// in a gap with no note (see `insertTimingFiller`). Neither does both.
struct RegridReport {
  std::size_t moved = 0;        // events whose tick changed
  std::size_t merged = 0;       // control events brought onto the previous event's tick
  std::size_t coarsenedRuns = 0; // control runs resampled onto a larger (writable) spacing
  std::int32_t worstShift = 0;  // largest tick move, in ticks
  std::size_t movedMaterially = 0;  // events moved by more than ~0.5 s (see the note where it is set)
  // THE TWO PASSES COUNTED APART, so a large shift can be attributed instead of guessed.
  std::size_t pass1Moved = 0;   // events pushed forward by the cursor clamp
  std::int32_t pass1Worst = 0;  // the largest such push, in ticks
  std::size_t pass1Materially = 0;  // and how many of them exceed ~0.5 s
  std::size_t pass2Moved = 0;   // events moved by the control-run resample
  std::int32_t pass2Worst = 0;
  std::size_t pass2Materially = 0;
  std::int32_t stretchedBy = 0; // how much later the track's end landed, in ticks
};

void regridTrackToWritableTicks(Track& track, RegridReport* report) {
  if (track.events.empty()) return;

  // PASS 1: A CURSOR CORRECTION, AND NOTHING ELSE. The stream's cursor is where the previous
  // note/rest/tie's BYTES leave it. An event the model placed BEHIND that cursor cannot be encoded at
  // all - a delta stream has no negative wait - so it is the only thing this pass moves. An event at
  // or after the cursor is carried byte-exactly, which is what makes the re-grid IDEMPOTENT: a model
  // that already spaces its controls correctly (the G2 gate re-encodes one) comes out unchanged.
  std::vector<std::int32_t> original;
  original.reserve(track.events.size());
  for (const Event& event : track.events) original.push_back(event.tick);

  {
    std::int32_t cursor = 0;
    // THE VOICE A NOTE LEAVES SOUNDING, so an event INSIDE that note's span is not "behind the cursor":
    // it is inside a note, and `insertTimingFiller` carries it there by rewriting the note's length code
    // and filling the ticks with ties. Clamping it here is what collapsed every per-frame volume macro
    // onto its note's end (1907 events on FF3 song 42, 188 of them by more than half a second).
    std::int32_t soundingUntil = 0;
    for (Event& event : track.events) {
      if (event.tick < cursor) {
        if (soundingUntil > event.tick) {
          // INSIDE THE SOUNDING NOTE: leave it where the model put it.
        } else {
          // COUNTED SEPARATELY FROM PASS 2. `movedMaterially` is reported per track and both passes can
          // set it, so without this split there is no way to tell which one owns a large shift - and
          // assuming (wrongly) that the resample owned it cost a round.
          report->pass1Moved += 1;
          const std::int32_t push = cursor - event.tick;
          report->pass1Worst = std::max(report->pass1Worst, push);
          if (push > 63) report->pass1Materially += 1;
          event.tick = cursor;
        }
      }
      const std::int32_t span = eventOwnsTime(event) ? std::max(spanOfOwnTime(event), 1) : 0;
      cursor = event.tick + span;
      if (event.category == Category::Rest) {
        soundingUntil = 0;
      } else if (span > 0) {
        soundingUntil = std::max(soundingUntil, event.tick + span);
      }
    }
  }

  // THE SOUNDING SPAN AT EACH EVENT, for pass 2. An in-note control run belongs to the note it lives in:
  // the resample must keep it inside that note, and a control closer than three ticks to the note's start
  // cannot be written at all (a note byte must hold a delta-table entry and 3 is the smallest).
  std::vector<std::int32_t> soundingUntilByIndex(track.events.size(), 0);
  std::vector<std::int32_t> soundingStartByIndex(track.events.size(), 0);
  {
    std::int32_t sounding = 0;
    std::int32_t voiceStart = 0;
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      soundingUntilByIndex[i] = sounding;
      soundingStartByIndex[i] = voiceStart;
      if (!eventOwnsTime(track.events[i])) continue;
      const std::int32_t span = std::max(spanOfOwnTime(track.events[i]), 1);
      if (track.events[i].category == Category::Rest) {
        sounding = 0;
        voiceStart = 0;
      } else {
        if (sounding <= track.events[i].tick) voiceStart = track.events[i].tick;
        sounding = std::max(sounding, track.events[i].tick + span);
      }
    }
  }

  // PASS 2: MAKE THE GAPS BETWEEN EVENTS WRITABLE, WITHOUT MOVING THE TRACK'S END OR LOSING A STEP.
  //
  // The delta table has no 1, no 2 and no 5, so those gaps cannot be written at all, and a NES envelope
  // advances one step per FRAME (2 master ticks), so nearly every step of an FF3 fade is an unwritable
  // gap. The two obvious repairs are both wrong, and both were measured:
  //
  //   * WIDEN every event to the next writable tick: FF3 song 42 grows 6156 -> 7441 ticks (+21 %), which
  //     desynchronises the five tracks and moves every loop end.
  //   * MERGE the two events onto one tick (what this pass used to do): the track keeps its length but the
  //     step is LOST, and the exported bytes read `tick 36, 36, 36, 36` - the whole fade collapsing to one
  //     level. That is the user's "the decay is still not working", and the gate pins it as `4 4 8 8`.
  //
  // THE THIRD WAY, which is this pass: RESAMPLE THE RUN INSIDE ITS OWN WINDOW. A window is the run of
  // controls between two events that own time (a note/tie/rest, whose span writes the time). The window's
  // length is fixed by those bounds, so the run can be spread over writable deltas that FIT - evenly, at
  // the largest delta the window affords - and every step survives at the cost of a coarser spacing. The
  // last control of a window keeps its tick, so the track's end cannot move, and `merged` stays zero so
  // the gate's "on their own ticks" check remains a real assertion.
  {
    std::size_t index = 0;
    while (index < track.events.size()) {
      if (eventOwnsTime(track.events[index])) {
        // AN UNWRITABLE GAP BEFORE A NOTE IS THE FILLER'S JOB, NOT A REASON TO MOVE THE NOTE.
        //
        // This used to move the time-owner's tick forward to the next writable one ("the one case where
        // the track does get longer, and it is counted"), and that move is one of the ways the exported
        // song ended up in a different time than the model: measured on FF3 song 42, the model's first
        // note sits at tick 12 and the export read it back at 13 after the widening.
        //
        // `insertTimingFiller` covers a 1-, 2- or 5-tick gap EXACTLY with `0xA2 NextNoteLength` followed
        // by a note-like byte, and `scratch/nes/a2_probe.cpp` decodes the bytes back to prove the clock
        // advances the full 2 ticks with the note staying on its own tick. The re-grid's remaining job is
        // the CONTROL runs, which pass 2 still resamples inside their own window.
        ++index;
        continue;
      }

      // The run of controls starting here, and the tick it must finish by: the next event that owns
      // time, or the track's own end when the run closes the track.
      std::size_t runEnd = index;
      while (runEnd < track.events.size() && !eventOwnsTime(track.events[runEnd])) ++runEnd;
      // A RUN WHOSE OWN GAPS ARE ALL WRITABLE IS CARRIED BYTE-EXACTLY. Re-spacing it would move ticks
      // the model deliberately chose (the gate pins this: a run at 4, 8, 12, 16 must NOT come back as
      // 8, 16, 24, 32), and the model is the authority on its own timing wherever the format allows it.
      // Only a run that actually contains an unwritable gap is resampled.
      bool needsResample = false;
      for (std::size_t i = index + 1; i < runEnd; ++i) {
        if (!gapIsWritable(track.events[i].tick - track.events[i - 1].tick)) {
          needsResample = true;
          break;
        }
      }
      if (!needsResample && index > 0 &&
          !gapIsWritable(track.events[index].tick - track.events[index - 1].tick)) {
        needsResample = true;
      }

      // A CONTROL LESS THAN THREE TICKS AFTER ITS NOTE'S START CANNOT BE PLACED AT ALL. The note's own
      // byte must end at the control (its span IS its length code), and the smallest entry the table can
      // write is 3 — so a step 1 or 2 ticks into the note has nowhere to go. It is moved to the earliest
      // tick the format can reach and counted, exactly as the resample below counts its own coarsening.
      const std::int32_t voiceStart =
          index < soundingStartByIndex.size() ? soundingStartByIndex[index] : 0;
      if (index < soundingUntilByIndex.size() && soundingUntilByIndex[index] > track.events[index].tick) {
        for (std::size_t i = index; i < runEnd; ++i) {
          if (track.events[i].category == Category::Loop) continue;
          if (track.events[i].tick - voiceStart >= 3) continue;
          const std::int32_t at = voiceStart + 3;
          ++report->moved;
          ++report->pass2Moved;
          const std::int32_t shift = std::abs(track.events[i].tick - at);
          report->pass2Worst = std::max(report->pass2Worst, shift);
          report->worstShift = std::max(report->worstShift, shift);
          if (shift > 63) report->pass2Materially += 1;
          track.events[i].tick = at;
        }
      }

      const std::int32_t runStart = track.events[index].tick;
      // THE WINDOW ENDS AT THE NOTE THE RUN LIVES IN — BUT ONLY FOR THE PART THAT LIVES IN IT.
      //
      // A control run inside a sounding note belongs to that note: letting it spread to the next
      // time-owner would drag a decay past the note's own end (measured on FF3 song 42 as `A9` volume
      // events displaced by up to 188 ticks). But a run that STARTS inside a note and CONTINUES past it
      // — the fade tail followed by a track's `LoopUntil` and its mode controls — must not be compressed
      // into the note either: bounding the whole run by the note pulled those closing controls 44+ ticks
      // early and shortened track 1's export. So only the in-note prefix is resampled within the note,
      // and the rest is walked again as a run of its own, with its own ticks.
      const std::int32_t soundingEnd =
          index < soundingUntilByIndex.size() ? soundingUntilByIndex[index] : 0;
      const std::int32_t windowEnd =
          runEnd < track.events.size() ? track.events[runEnd].tick : track.events.back().tick;
      const bool insideNote = soundingEnd > runStart;
      std::size_t resampleEnd = runEnd;
      if (insideNote) {
        while (resampleEnd > index && track.events[resampleEnd - 1].tick > soundingEnd) --resampleEnd;
      }
      const bool noteBounded = insideNote && resampleEnd > index;
      const std::int32_t bound = noteBounded ? std::min(soundingEnd, windowEnd) : windowEnd;
      const std::int32_t available = std::max(bound - runStart, 0);
      const std::int32_t count = static_cast<std::int32_t>(resampleEnd - index);

      // ===============================================================================================
      // THE RUN IS NO LONGER RESAMPLED, AND THAT IS THE FIX FOR THE VOLUME MACROS.
      // ===============================================================================================
      //
      // This block used to spread the run EVENLY over the window at the largest delta that fitted it:
      //
      //     chosen = the largest {192..3} with  chosen * (count-1) <= window
      //
      // which is the OPPOSITE of preserving the model's timing. A NES macro is a decay of a few ticks
      // inside a note that lasts many, so the window is always far longer than the run and `chosen` came
      // out at 4 or 6 - STRETCHING a six-tick decay across the rest of the note. Measured on FF1 Ship
      // (song 4) track 1 by `tests/nes_volume.cpp`: the model held 93 after its last step at tick 1694,
      // and the export produced a 59-50-42-33-42-50-59-67 dip in the middle of that hold (peak error 60,
      // RMS 9.96 of 127 units). FF3 Battle 1 was worse: peak 101, RMS 29.25. That is the user's "the
      // volumes still aren't 100%", and it is heard as a macro that slides when it should snap.
      //
      // THE RESAMPLE IS NOT NEEDED ANY MORE. The gaps it existed for are 1, 2 and 5 ticks (the delta
      // table has no such entries), and `insertTimingFiller` now covers exactly those with
      // `0xA2 NextNoteLength` plus a TIe or REST - pushed and proven by `scratch/nes/a2_probe.cpp`, which
      // decodes the bytes back and watches the clock advance the full 1, 2 or 5 ticks. The one case the
      // filler cannot express is a control closer than THREE ticks to the start of the note it lives in
      // (the note byte itself must hold a table entry), and that case is handled just above by moving the
      // step to `voiceStart + 3` - a one-tick move, not a re-spacing.
      //
      // So the model's ticks are the authority wherever the format can write them, which is the property
      // `gate_g2_akao_roundtrip` asserts and which the volume macro depends on completely.
      if (needsResample && count > 1 && available > 0) {
        // Counted, so the report stays honest about how many runs NEEDED a repair. The repair is now
        // the filler's, not this pass's, so the count is all that is left to do here.
        ++report->coarsenedRuns;
      }
      index = resampleEnd > index ? resampleEnd : runEnd;
    }
  }

  const std::int32_t wantedEnd = std::max(original.back(), 0);
  report->stretchedBy = std::max(track.events.back().tick - wantedEnd, 0);

  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].tick != original[i]) {
      ++report->moved;
      const std::int32_t shift = track.events[i].tick - original[i];
      report->worstShift = std::max(report->worstShift, shift);      // A SHIFT THE EAR CAN ACTUALLY NOTICE. `worstShift` alone is a poor signal: it reports the single
      // largest move, and one resampled control run can be large in ticks while landing inside a note
      // that was going to sound for that long anyway. This counts the events moved by more than about
      // 0.5 s at the NES frame law (63 ticks, since one frame is 2 master ticks and 7.58 ms), which is
      // the number that says whether a listener could hear the model's timing being rewritten.
      if (shift > 63) ++report->movedMaterially;
    }
  }
}

Event timingRest(std::uint8_t opcode, std::int32_t tick, std::int32_t delta) {
  Event rest;
  rest.opcode = opcode;
  rest.category = Category::Rest;
  rest.mnemonic = "Rest";
  rest.tick = tick;
  rest.deltaTime = delta;
  rest.duration = delta;
  return rest;
}

// FILLER BYTES OF ONE FAMILY, COVERING EXACTLY `ticks`, appended to `laid` from `at`.
//
// `family` is 0x8F for a REST and 0x84 for a TIE — the two families that advance the clock without
// keying a note. The delta table's smallest entry is 3, so a span of 1, 2 or 5 ticks has no sum; those
// are covered by `0xA2 NextNoteLength`, whose operand becomes the delta of the NEXT note-like byte — and
// both a rest and a tie are note-like, so the same trick covers either family.
//
// Returns the ticks covered, which equals `ticks` on success.
std::int32_t pushFiller(std::vector<Event>& laid, std::int32_t at, std::int32_t ticks, int family,
                        bool isRest) {
  std::int32_t covered = 0;
  for (const DurationByte& byte : durationBytesFor(ticks, family)) {
    Event filler;
    filler.opcode = byte.opcode;
    filler.category = isRest ? Category::Rest : Category::Tie;
    filler.mnemonic = isRest ? "Rest" : "Tie";
    filler.tick = at + covered;
    filler.deltaTime = byte.ticks;
    filler.duration = byte.ticks;
    laid.push_back(filler);
    covered += byte.ticks;
  }
  const std::int32_t remaining = ticks - covered;
  if (remaining >= 1 && remaining <= 255) {
    Event length;
    length.opcode = 0xA2;  // NextNoteLength
    length.category = Category::Control;
    length.mnemonic = "NextNoteLength";
    length.tick = at + covered;
    length.operand = remaining;
    length.operandBytes = 1;
    length.raw[0] = static_cast<std::uint8_t>(remaining);
    laid.push_back(length);
    // The one-time delta is consumed by the next note-like byte, so this byte's own table entry is
    // irrelevant; delta 3 is the smallest the table can write and the operand overrides it.
    Event filler;
    filler.opcode = static_cast<std::uint8_t>(family + 2);
    filler.category = isRest ? Category::Rest : Category::Tie;
    filler.mnemonic = isRest ? "Rest" : "Tie";
    filler.tick = at + covered;
    filler.deltaTime = remaining;
    filler.duration = remaining;
    laid.push_back(filler);
    covered = ticks;
  }
  return covered;
}

// Give the track the timing bytes its model ticks require, and report the old -> new EVENT INDEX
// map so the loop bookkeeping (which is index-valued in an image-less model) can follow the inserts.
//
// Returns false when a tick cannot be reached. `regridTrackToWritableTicks` has already made every
// gap writable, so a failure here means the model is self-inconsistent in a way the re-grid could
// not repair - an event behind the tick the note spans have reached, or a note/tie/rest that writes
// no span at all - and it says so rather than emitting a stream that plays at the wrong time.
bool insertTimingFiller(Track& track, std::vector<std::uint32_t>& newIndex,
                        const char** why, std::size_t* repairedNearStart, std::size_t* gatesCut,
                        std::size_t* attacksDropped) {
  std::vector<Event> laid;
  laid.reserve(track.events.size());
  newIndex.assign(track.events.size(), 0);

  std::int32_t cursor = 0;
  // THE VOICE A NOTE LEAVES SOUNDING, AND THE EVENT THAT OWNS TIME.
  //
  // An event can land INSIDE a note's span, and for an imported NES song that is the ordinary case: the
  // hub lands a note's own volume macro (and this round's pitch-slide steps) at their ticks, and those
  // ticks are inside the note the macro belongs to. A note byte carries its span IN ITS OPCODE'S LENGTH
  // CODE, so a note that owns all of its span leaves the cursor at the note's end and every curve step
  // before it is "behind" the cursor — the re-grid's pass 1 then pushes them all to the note's end and a
  // per-frame decay collapses onto the note boundary. That is the user's "FF1/2/3 do not export their
  // volumes", and it was measured: 1907 events clamped on FF3 song 42, 188 of them by more than 0.5 s.
  //
  // THE REPAIR IS A TIE, AND IT REQUIRES REWRITING THE NOTE'S OWN BYTE. Two things happen when an event
  // lands inside a sounding note:
  //
  //   * the note's length code is rewritten so its delta ends where the event is (a note holds ONE table
  //     entry, so the ticks it gives up are carried by ties — the same voice, no re-attack);
  //   * the ticks from there to the event are covered with TIE bytes, never rests: a rest is note-like
  //     and would silence the voice, while a tie extends it. This is the division of labour
  //     `nes_to_akao.cpp` names ("the model inserts the TIE bytes that carry time inside a note").
  //
  // MEASURED with `scratch/nes/a2_probe.cpp`, which lays a model out, encodes it and decodes it back:
  // case B is a note spanning 10..22 with `A3` steps at 14 and 18, and before this they came back at 22
  // and 22 (the collapse); after, at 14 and 18 with the voice still sounding to 22.
  std::int32_t soundingUntil = 0;
  std::size_t lastOwnTime = static_cast<std::size_t>(-1);
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const Event& event = track.events[i];
    const std::int32_t target = event.tick;

    if (target < cursor) {
      const bool haveOwner = lastOwnTime != static_cast<std::size_t>(-1);
      const std::int32_t sinceOwner = haveOwner ? target - laid[lastOwnTime].tick : -1;
      const bool insideSoundingNote =
          haveOwner && soundingUntil > target && laid[lastOwnTime].tick < target &&
          laid[lastOwnTime].category != Category::Rest;

      if (haveOwner && eventOwnsTime(event)) {
        // (1) AN ATTACK THAT OVERLAPS THE NOTE BEFORE IT.
        //
        // A track is monophonic: the previous note's byte IS the wait to the next event, so a note
        // cannot begin before the previous one has ended. The gate is CUT at the new attack - the
        // attacks are what the ear hears, and the audible tail is the part the format forces us to
        // give up. Measured on Mario 64 "02 Title Theme" (2026-11-17 N64 audit, FF7 driver): 256 of
        // track 17's 1452 notes and 30 of track 21's 874 overlap the note before them by up to 3 ticks,
        // because the N64 import rounds a gate with no usable duration UP to the model's shortest note.
        //
        // A STEP OF 1 OR 2 TICKS HAS NO WAIT AT ALL (the delta table starts at 3), so two attacks that
        // close cannot BOTH be played by any arrangement of bytes. The second is dropped rather than
        // moving either attack: the track's clock stays exact, one 7-15 ms flam is lost, and the count
        // is reported. What must never happen again is the old answer - returning false, which made the
        // caller write the WHOLE track with no time bytes and rush it 2.4x-4.2x.
        if (sinceOwner >= 3) {
          const auto table = deltaTimeTable();
          int index = -1;
          std::int32_t chosen = 0;
          for (std::size_t k = 0; k < table.size(); ++k) {
            if (static_cast<std::int32_t>(table[k]) <= sinceOwner &&
                static_cast<std::int32_t>(table[k]) > chosen) {
              chosen = static_cast<std::int32_t>(table[k]);
              index = static_cast<int>(k);
            }
          }
          if (index >= 0) {
            Event& owner = laid[lastOwnTime];
            owner.opcode = static_cast<std::uint8_t>(owner.opcode - (owner.opcode % 11) + index);
            owner.deltaTime = chosen;
            owner.duration = chosen;
            cursor = owner.tick + chosen;
            soundingUntil = std::min(soundingUntil, cursor);
            if (gatesCut != nullptr) ++(*gatesCut);
          }
        } else {
          if (attacksDropped != nullptr) ++(*attacksDropped);
          newIndex[i] = laid.empty() ? 0u : static_cast<std::uint32_t>(laid.size() - 1);
          continue;
        }
      } else if (event.category == Category::Loop && haveOwner && sinceOwner >= 1 &&
                 sinceOwner <= 2 && laid[lastOwnTime].tick < target) {
        // Keep LoopStart/LoopEnd (e.g. 0xC8) at its exact tick without pushing it past the
        // loop point: override the preceding note/tie/rest's length to `sinceOwner` via 0xA2.
        const std::size_t ownerIdx = lastOwnTime;
        if (ownerIdx > 0 && laid[ownerIdx - 1].opcode == 0xA2) {
          laid[ownerIdx - 1].raw[0] = static_cast<std::uint8_t>(sinceOwner);
          laid[ownerIdx - 1].operand = sinceOwner;
        } else {
          Event length;
          length.opcode = 0xA2;
          length.category = Category::Control;
          length.mnemonic = "NextNoteLength";
          length.tick = laid[ownerIdx].tick;
          length.operand = sinceOwner;
          length.operandBytes = 1;
          length.raw[0] = static_cast<std::uint8_t>(sinceOwner);
          laid.insert(laid.begin() + static_cast<std::ptrdiff_t>(ownerIdx), length);
          ++lastOwnTime;
          for (std::size_t k = 0; k < i; ++k) {
            if (newIndex[k] >= ownerIdx) ++newIndex[k];
          }
        }
        Event& owner = laid[lastOwnTime];
        owner.deltaTime = sinceOwner;
        owner.duration = sinceOwner;
        cursor = target;
        if (owner.category != Category::Rest) {
          soundingUntil = std::min(soundingUntil, cursor);
        } else {
          soundingUntil = 0;
        }
      } else {
        // (2) A CONTROL AT, OR ONE OR TWO TICKS AFTER, ITS NOTE'S OWN START - AND WHY THIS IS NOT A
        // FAILURE.
        //
        // The hub puts a note's own level/envelope control AFTER the note, on the note's tick (the N64
        // landing is the measured case: 1450 of track 17's 1451 controls and 669 of track 21's 671 sit
        // exactly on a note's start). A step at the note's own tick is a same-tick cluster, which the
        // format writes perfectly well; a step 1 or 2 ticks into the note is the case the re-grid's
        // pass 2 is supposed to move to the note's third tick.
        //
        // Neither can be written ONCE THE NOTE IS ALREADY IN THE STREAM, because the note's byte IS
        // its span: the cursor sits at the note's end, and the smallest wait the delta table can write
        // is 3. That used to return false, and the caller's answer to false was to write the whole
        // track with NO time bytes - so the track's clock advanced only where a note's own span carried
        // it, and the track rushed. Measured on the same Mario 64 export: tracks 17 and 21 of 23 came
        // back with 1452 and 874 notes packed into 6054 and 3496 ticks instead of 14594 and 14548 - a
        // 2.4x and 4.2x rush, the user's "track 1 was all over the place".
        //
        // So the step is MOVED to the first tick the format can reach, exactly as pass 2 already moves
        // the in-note steps it catches, and the move (at most 3 ticks, 22 ms at the FF7 tempo law) is
        // counted and reported instead of being invisible. A rushed track is never the better answer.
        const bool repairableNearStart =
            event.category == Category::Control && haveOwner &&
            laid[lastOwnTime].category != Category::Rest && laid[lastOwnTime].tick <= target &&
            sinceOwner < 3;
        if (!insideSoundingNote && !repairableNearStart) {
          *why = "an event's model tick is behind the tick its track has already reached";
          return false;
        }
        // 1. THE NOTE'S OWN BYTE ENDS WHERE THIS EVENT IS. Its opcode is `family + lengthIndex`, so
        //    the index is what changes; `deltaTime`/`duration` follow it so the cursor agrees.
        Event& owner = laid[lastOwnTime];
        std::int32_t want = sinceOwner;
        if (want < 3) {
          // The note's own byte must end no sooner than the table's smallest entry, so a 1- or 2-tick
          // step (or a step on the note's own tick) is carried by ending the note at 3 and putting the
          // control there. A note that was going to sound longer is continued by the ties the gap fill
          // below emits, exactly as the in-note repair already does.
          want = 3;
          if (repairedNearStart != nullptr) ++(*repairedNearStart);
        }
        const auto table = deltaTimeTable();
        int index = -1;
        std::int32_t chosen = 0;
        for (std::size_t k = 0; k < table.size(); ++k) {
          if (static_cast<std::int32_t>(table[k]) <= want &&
              static_cast<std::int32_t>(table[k]) > chosen) {
            chosen = static_cast<std::int32_t>(table[k]);
            index = static_cast<int>(k);
          }
        }
        if (index < 0) {
          // Unreachable while `want >= 3`: 3 is the table's smallest entry and it always fits. Kept so
          // a future table change fails loudly instead of writing a time the decoder will not read back.
          *why = "the duration table cannot write the gap this event needs";
          return false;
        }
        owner.opcode = static_cast<std::uint8_t>(owner.opcode - (owner.opcode % 11) + index);
        owner.deltaTime = chosen;
        owner.duration = chosen;
        cursor = owner.tick + chosen;
        // 2. THE TICKS THE NOTE GAVE UP ARE TIES, up to the event's own tick.
        if (cursor < target) {
          const std::int32_t covered =
              pushFiller(laid, cursor, target - cursor, 0x84, /*isRest=*/false);
          if (covered != target - cursor) {
            *why = "the ticks inside a note are not expressible with the duration table";
            return false;
          }
          cursor = target;
        }
      }
    }
    const std::int32_t gap = target - cursor;
    if (gap > 0) {
      // THE PART OF THE GAP A VOICE IS SOUNDING THROUGH IS CARRIED BY TIES; the rest by rests.
      const std::int32_t tieTicks =
          std::max<std::int32_t>(0, std::min(gap, soundingUntil - cursor));
      std::int32_t covered = 0;
      if (tieTicks > 0) covered += pushFiller(laid, cursor, tieTicks, 0x84, /*isRest=*/false);
      const std::int32_t restTicks = gap - covered;
      if (restTicks > 0) covered += pushFiller(laid, cursor + covered, restTicks, 0x8F, true);
      // THE GAPS THE DURATION TABLE CANNOT SUM, AND WHY THIS IS THE FIX FOR THE DECAY.
      //
      // The table's smallest entry is 3, so a gap of 1 or 2 ticks has NO sum: `restBytesToCover` covers
      // nothing, and this function used to return false - "a gap between two events is not expressible
      // with the duration table" - which dropped the whole track's timing and made the export fall back
      // to writing the events with no rests at all. Every FF3 envelope step is 2 master ticks apart (one
      // per NES frame), so that fallback was EVERY track: the exported `0xA3 Volume` bytes ended up
      // adjacent, the decoder's clock never moved, and the disassembly read them all at one tick. That
      // is the user's "the decay is still not working", and it was never a format limitation.
      //
      // `0xA2 NextNoteLength` takes one operand which becomes the delta of the NEXT note-like byte
      // (akao_seq.cpp: `useOneTime` -> `delta = oneTimeDeltaTime`), and a REST is note-like - so
      // `A2 n` followed by a rest byte waits exactly n ticks. `pushFiller` does the same for a tie, so a
      // 1- or 2-tick span inside a note is covered as exactly as one between notes.
      if (covered != gap) {
        *why = "a gap between two events is not expressible with the duration table";
        return false;
      }
      cursor = target;
    }

    newIndex[i] = static_cast<std::uint32_t>(laid.size());
    laid.push_back(event);
    if (eventOwnsTime(event)) {
      const std::int32_t span = spanOfOwnTime(event);
      if (span <= 0) {
        *why = "a note/tie/rest writes no span, so it would not advance the stream's clock";
        return false;
      }
      lastOwnTime = laid.size() - 1;
      if (event.category == Category::Rest) {
        soundingUntil = 0;  // a rest ends the voice, so nothing after it is inside a note
      } else {
        soundingUntil = std::max(soundingUntil, event.tick + span);
      }
      cursor += span;
    }
  }

  track.events = std::move(laid);
  return true;
}

// =============================================================================
// THE INITIAL-STATE CLUSTER THE REAL DRIVER AND THE PSF PLAYERS REQUIRE
// =============================================================================
//
// An exported sequence is played by the real PS1 AKAO driver, and that driver does not trust the
// sequence to be well-formed: it looks for the song's initial state - Tempo (0xE8), TimeSignature
// (0xFD, timebase then beats) and Measure (0xFE) - near the top of the first track, and until it
// finds a consistent trio it does not play the sequence at all. The independent PSF player's own
// detector (`psf2_provider_audacious.cc`, `audacious_akao_initial_state_from_track`) applies the
// same rule as a scan of TRACK 1'S FIRST 128 BYTES: the E8, FD and FE opcodes must all be found
// there, with the three addresses inside one 64-byte window. When one is missing the file reports
// `akaoDetected=0`/`driverType=0` and external players present it as an unrecognised, corrupt
// stream - the user's "the PSF stream is corrupted and doesn't play music".
//
// WHY TRACK 1 CAN LOSE THE TRIO (measured 2026-10-18 on the current build). Lane-consolidated
// FF8/FF9 conversions copy a source track's events - including its tick-0 globals - onto a lane,
// and a source track that states the tempo can be consolidated onto a LATER track while the first
// output track ends up with the default FD/FE block instead:
//
//   FF9 412 merged   track 1: fd 30 04 fe 01 00 ...   the only tempo: +0x404C/+0x4063 on track 23
//   FF9 415 merged   track 1: fd 30 04 fe 01 00 ...   detected=0 before this fix
//   FF9 416 merged   track 1: fd 30 04 fe 01 00 ...   its first E8 is on track 2 at +0xD7C
//   FF8 303 merged   track 1: fd 30 04 fe 01 00 ...   tempo E8 tick 0 at +0x3438 on a later track
//
// All four reported akaoDetected=0 driverType=0 through the PSF-SPU-Player oracle before this fix,
// while the non-consolidated FF9 controls (105/131/205/409/119) kept the trio on track 1 and
// detected=1. Moving the tick-0 trio to the FRONT of track 1 turns 412/415/416 and FF8 303 into
// detected=1 driverType=1 (docs/76 section 12 and docs/68 section 68.9 carry the measured tables).
//
// THE RULES, so playback semantics do not change:
//   * only TICK-0 global events move. A later E8 is a tempo change and stays where it is; the front
//     cluster then takes the model's own first tempo value as its initial tempo.
//   * the trio is laid down consecutively as FD, FE, E8, which keeps all three addresses inside the
//     detector's 64-byte window whatever their operand bytes are.
//   * nothing is added or moved when track 1 already carries a trio the detector would accept, so an
//     already-good sequence stays byte-identical (the NES export's `FD 30 04 | FE 01 00 | ... | E8`
//     inside its first 13 bytes is the measured example, and so are the FF9/FF8 non-merged controls).
//   * a missing FD/FE is filled with the format's own defaults: `FD 30 04` is 48 ticks per beat
//     (this repo's kPpqn) in 4/4 and `FE 01 00` is measure 1 - the values the reference conversions
//     already carry, and `0xFE Measure` carries TWO operand bytes (a one-operand version swallowed
//     the next event's opcode once: `psfinfo --disasm` read `0xD0 LegatoOn` back as `Measure 53249`
//     = 0xD001 on the FF1 NES import).
//   * a missing E8 is filled with the model's first tempo; a model with no tempo at all gets
//     `0x4444` (80 BPM), the fallback period both importers already use for their status length, so
//     the two figures cannot disagree.
//
// This runs from `layoutImageLessSequence` - the one path that gives an image-less model its byte
// layout, used by every FF8/FF9/SNES/NES export - and NOT for a decoded FF7 model that carries its
// own bytes: that one is re-encoded byte-exactly through `encodePreservingSource`, where moving an
// event would collide with the overlay, and a real FF7 sequence already contains the trio.
constexpr std::uint8_t kOpTempo = 0xE8;
constexpr std::uint8_t kOpTimeSignature = 0xFD;
constexpr std::uint8_t kOpMeasure = 0xFE;
constexpr std::uint16_t kFallbackTempoPeriod = 0x4444;  // 80 BPM, the importers' own fallback
constexpr std::uint32_t kInitialStateScanBytes = 128;   // detector: track start .. start + 128
constexpr std::uint32_t kInitialStateWindowBytes = 64;  // detector: pairwise address distance
constexpr std::uint8_t kDefaultBeatsPerMeasure = 4;

// WOULD THE DETECTOR ACCEPT THIS TRACK ALREADY? It is a byte scan, so this simulates the layout's
// byte positions for the leading run of tick-0, non-timing events: those are laid down one after
// another with no filler between them. The walk stops at the first later-tick event (timing filler
// goes in front of it) or note/tie/rest (the re-grid's cursor moves every following tick-0 event),
// beyond which the byte position is no longer knowable from the model alone - the conservative
// answer there is "not yet normalised", which changes bytes only for a file that would fail.
bool initialClusterPresent(const Track& track) {
  std::uint32_t position = 0;
  std::uint32_t timeSignatureAt = 0;
  std::uint32_t measureAt = 0;
  std::uint32_t tempoAt = 0;
  bool haveTimeSignature = false;
  bool haveMeasure = false;
  bool haveTempo = false;
  for (const Event& event : track.events) {
    if (event.tick != 0) break;
    if (event.category == Category::Note || event.category == Category::Tie ||
        event.category == Category::Rest) {
      break;
    }
    if (!haveTimeSignature && event.opcode == kOpTimeSignature) {
      if (event.operandBytes >= 2 && event.raw[0] >= 12 && event.raw[0] <= 192 &&
          192 % event.raw[0] == 0 && event.raw[1] >= 1 && event.raw[1] <= 16) {
        timeSignatureAt = position;
        haveTimeSignature = true;
      }
    } else if (!haveMeasure && event.opcode == kOpMeasure) {
      measureAt = position;
      haveMeasure = true;
    } else if (!haveTempo && event.opcode == kOpTempo) {
      if (event.operandBytes >= 2 && (event.raw[0] != 0 || event.raw[1] != 0)) {
        tempoAt = position;
        haveTempo = true;
      }
    }
    position += 1u + event.operandBytes;
    if (haveTimeSignature && haveMeasure && haveTempo) break;
  }
  if (!haveTimeSignature || !haveMeasure || !haveTempo) return false;
  const std::uint32_t last = std::max(tempoAt, std::max(timeSignatureAt, measureAt));
  const std::uint32_t first = std::min(tempoAt, std::min(timeSignatureAt, measureAt));
  // `last + 2` because the widest of the three carries two operand bytes and the detector requires
  // them inside its scan (`address + 2 < limit`); the pairwise rule is the 64-byte window.
  return last + 2u < kInitialStateScanBytes && last - first <= kInitialStateWindowBytes;
}

struct InitialStateCandidate {
  bool found = false;
  std::size_t track = 0;
  std::size_t index = 0;
  Event event{};
};

// The first USABLE tick-0 event of `opcode` anywhere in the model. Usable means the detector's own
// validity test (`tempo != 0`, timebase dividing 192, 1..16 beats), so an invalid event cannot be
// moved into the block and silently keep the file unrecognised.
InitialStateCandidate findInitialStateEvent(const Sequence& seq, std::uint8_t opcode) {
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const std::vector<Event>& events = seq.tracks[t].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& event = events[i];
      if (event.tick != 0 || event.opcode != opcode) continue;
      if (opcode == kOpTimeSignature) {
        if (event.operandBytes < 2 || event.raw[0] < 12 || event.raw[0] > 192 ||
            192 % event.raw[0] != 0 || event.raw[1] < 1 || event.raw[1] > 16) {
          continue;
        }
      } else if (opcode == kOpTempo) {
        if (event.operandBytes < 2 || (event.raw[0] == 0 && event.raw[1] == 0)) continue;
      }
      return InitialStateCandidate{true, t, i, event};
    }
  }
  return {};
}

// A tick-0 event with explicit operands, for the cases where the model has no usable one at all.
Event makeInitialStateEvent(std::uint8_t opcode, const char* mnemonic, Category category,
                            std::uint8_t first, std::uint8_t second) {
  Event event;
  event.opcode = opcode;
  event.mnemonic = mnemonic;
  event.category = category;
  event.operandBytes = 2;
  event.raw[0] = first;
  event.raw[1] = second;
  event.operand = static_cast<std::int32_t>(first) | (static_cast<std::int32_t>(second) << 8);
  event.tick = 0;
  return event;
}

// THE ONE PLACE THE EXPORTED SEQUENCE IS NORMALISED FOR ITS DRIVER.
//
// Idempotent: a sequence that already carries a detectable trio is returned untouched, byte for
// byte, so a re-layout (and every already-good export) is a no-op.
void normaliseInitialStateBlock(Sequence& seq) {
  if (seq.tracks.empty()) return;
  if (initialClusterPresent(seq.tracks.front())) return;

  const InitialStateCandidate timeSignature = findInitialStateEvent(seq, kOpTimeSignature);
  const InitialStateCandidate measure = findInitialStateEvent(seq, kOpMeasure);
  const InitialStateCandidate tempo = findInitialStateEvent(seq, kOpTempo);

  std::vector<Event> block;
  block.reserve(3);
  // Per slot: the source event when one was moved (or copied), and whether the source can lose it.
  std::vector<std::size_t> sourceTrack(3, 0);
  std::vector<std::size_t> sourceIndex(3, 0);
  std::vector<bool> sourceUsable(3, false);
  std::vector<bool> removable(3, false);
  std::string movedFrom;
  std::string keptInPlace;
  std::string injected;

  const auto takeFromModel = [&](std::size_t slot, const InitialStateCandidate& candidate,
                                 const char* label) {
    sourceUsable[slot] = true;
    sourceTrack[slot] = candidate.track;
    sourceIndex[slot] = candidate.index;
    // NEVER LEAVE A TRACK EMPTY. A lane that held only the tick-0 trio would otherwise become a
    // track with no events; it keeps its event and the block gets the tick-0 copy instead.
    removable[slot] = seq.tracks[candidate.track].events.size() > 1;
    if (removable[slot]) {
      if (!movedFrom.empty()) movedFrom += ", ";
      movedFrom += std::string(label) + " from track " + std::to_string(candidate.track + 1);
    } else {
      if (!keptInPlace.empty()) keptInPlace += ", ";
      keptInPlace += std::string(label) + " (its track's only event)";
    }
  };

  if (timeSignature.found) {
    block.push_back(timeSignature.event);
    takeFromModel(0, timeSignature, "FD TimeSignature");
  } else {
    block.push_back(makeInitialStateEvent(kOpTimeSignature, "TimeSignature", Category::Meter,
                                          static_cast<std::uint8_t>(kPpqn),
                                          kDefaultBeatsPerMeasure));
    injected += "FD 30 04 (48 ticks/beat, 4/4)";
  }

  if (measure.found) {
    block.push_back(measure.event);
    takeFromModel(1, measure, "FE Measure");
  } else {
    block.push_back(
        makeInitialStateEvent(kOpMeasure, "Measure", Category::Meter, 1u, 0u));
    if (!injected.empty()) injected += ", ";
    injected += "FE 01 00 (measure 1)";
  }

  if (tempo.found) {
    block.push_back(tempo.event);
    takeFromModel(2, tempo, "E8 Tempo");
  } else {
    // NO TICK-0 TEMPO IN THE MODEL. Use the model's first tempo value even when it is stated later -
    // that value is what the model says the song runs at, and without any tick-0 E8 the stream would
    // otherwise start at the driver's own default. A model with no tempo at all gets 0x4444.
    Event event{};
    bool haveValue = false;
    for (const Track& track : seq.tracks) {
      for (const Event& candidate : track.events) {
        if (candidate.opcode != kOpTempo || candidate.operandBytes < 2) continue;
        if (candidate.raw[0] == 0 && candidate.raw[1] == 0) continue;
        event = candidate;
        event.tick = 0;
        haveValue = true;
        break;
      }
      if (haveValue) break;
    }
    if (haveValue) {
      injected += "E8 with the model's first tempo (" +
                  std::to_string(event.raw[0] | (event.raw[1] << 8)) + ")";
    } else {
      event = makeInitialStateEvent(kOpTempo, "Tempo", Category::Tempo,
                                    static_cast<std::uint8_t>(kFallbackTempoPeriod & 0xFF),
                                    static_cast<std::uint8_t>(kFallbackTempoPeriod >> 8));
      if (!injected.empty()) injected += ", ";
      injected += "E8 44 44 (80 BPM fallback: the model has no tempo event)";
    }
    block.push_back(std::move(event));
  }

  struct Removal {
    std::size_t track = 0;
    std::size_t index = 0;
    std::size_t blockPosition = 0;
  };
  std::vector<Removal> removals;
  for (std::size_t slot = 0; slot < 3; ++slot) {
    if (!sourceUsable[slot] || !removable[slot]) continue;
    removals.push_back(Removal{sourceTrack[slot], sourceIndex[slot], slot});
  }

  // REMAP EVERY INDEX BEFORE ANYTHING MOVES. An image-less model keeps Loop/Jump destinations and
  // Track::loopPoint/loopEnd as INDEXES into the event list (`layoutImageLessSequence` converts them
  // to byte offsets at the very end), so an insertion at the front and a removal later in a track
  // both have to be carried into that bookkeeping or a loop would land inside another event.
  std::vector<std::vector<std::uint32_t>> oldToNew(seq.tracks.size());
  std::vector<std::vector<bool>> removed(seq.tracks.size());
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const std::vector<Event>& events = seq.tracks[t].events;
    oldToNew[t].resize(events.size(), 0);
    removed[t].assign(events.size(), false);
    std::uint32_t kept = 0;
    for (std::size_t i = 0; i < events.size(); ++i) {
      bool isRemoved = false;
      for (const Removal& removal : removals) {
        if (removal.track != t || removal.index != i) continue;
        oldToNew[t][i] = static_cast<std::uint32_t>(removal.blockPosition);
        removed[t][i] = true;
        isRemoved = true;
        break;
      }
      if (isRemoved) continue;
      // Track 1 gains the block at the front, so every kept event moves along by its size.
      oldToNew[t][i] =
          kept + (t == 0 ? static_cast<std::uint32_t>(block.size()) : std::uint32_t{0});
      ++kept;
    }
  }

  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const bool changed =
        t == 0 || std::any_of(removed[t].begin(), removed[t].end(), [](bool value) { return value; });
    if (!changed) continue;
    Track& track = seq.tracks[t];
    std::vector<Event> rebuilt;
    rebuilt.reserve(track.events.size() + (t == 0 ? block.size() : 0));
    if (t == 0) rebuilt = block;
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      if (removed[t][i]) continue;
      rebuilt.push_back(track.events[i]);
    }
    for (Event& event : rebuilt) {
      if (event.category != Category::Loop && event.category != Category::Jump) continue;
      if (static_cast<std::size_t>(event.target) >= oldToNew[t].size()) continue;
      event.target = oldToNew[t][event.target];
    }
    if (track.loopPoint != 0 && static_cast<std::size_t>(track.loopPoint) < oldToNew[t].size()) {
      track.loopPoint = oldToNew[t][track.loopPoint];
    }
    if (track.loopEnd != 0 && static_cast<std::size_t>(track.loopEnd) < oldToNew[t].size()) {
      track.loopEnd = oldToNew[t][track.loopEnd];
    }
    track.events = std::move(rebuilt);
  }

  // REPORT WHAT WAS REWRITTEN. The export log carries `Sequence::diagnostics`, so the fix is visible
  // per file instead of being inferred from the bytes.
  std::string detail =
      "initial-state cluster normalised for the PSF players' early-format detector (track 1's first "
      "128 bytes, 64-byte window): ";
  if (!movedFrom.empty()) detail += "moved " + movedFrom;
  if (!movedFrom.empty() && (!injected.empty() || !keptInPlace.empty())) detail += "; ";
  if (!injected.empty()) detail += "inserted " + injected;
  if (!injected.empty() && !keptInPlace.empty()) detail += "; ";
  if (!keptInPlace.empty()) detail += "kept " + keptInPlace;
  if (movedFrom.empty() && injected.empty() && keptInPlace.empty()) detail += "no event needed to move";
  seq.diagnostics.push_back(detail);
}

}  // namespace

// THE OCTAVE STATE AN ABSOLUTE-KEY MODEL CANNOT CARRY BY ITS BYTES.
//
// A V3.x note byte carries a pitch class and the octave comes from the track's 0xA5 command; the V3
// writer derives that state from `Event::key` itself (akao_v3_encode.cpp), which is why every non-FF7
// importer folds the octave into the key and emits no 0xA5. The FF7 writer cannot: V1_0's note byte is
// also pitchClass*11+durationIndex and `encode` writes events byte-identically, so an image-less model
// exported to an FF7 host used to transpose every note down by its octave (measured on the Xenogears
// chain: key 76 decoded as 4, key 84 as 0). The octave is part of V1_0's BYTE LAYOUT, so it is derived
// here, next to the other layout passes, rather than in one importer:
//
//   * an explicit 0xA5 in the model sets the state and is not duplicated;
//   * otherwise an `A5 <octave>` is inserted immediately before the first note of each new octave;
//   * a note opcode's pitch-class part is rewritten from `Event::key` (a model built by a non-FF7
//     importer can carry any duration index), keeping its duration index.
//
// Loop/Jump destinations are EVENT INDEXES at this point in the layout, so they are remapped with the
// inserted events; a decoded FF7 model is not affected because its events already carry the 0xA5s.
bool insertOctaveStateFromKeys(Sequence& seq) {
  bool inserted = false;
  for (Track& track : seq.tracks) {
    std::vector<Event> rebuilt;
    rebuilt.reserve(track.events.size() + 8);
    std::vector<std::uint32_t> oldToNew(track.events.size(), 0);
    std::set<std::uint32_t> jumpTargets;
    for (const Event& ev : track.events) {
      if ((ev.category == Category::Jump || ev.category == Category::Loop) && ev.target != 0) {
        jumpTargets.insert(ev.target);
      }
    }
    int octaveState = -1;
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      Event& event = track.events[i];
      oldToNew[i] = static_cast<std::uint32_t>(rebuilt.size());
      if ((event.category == Category::Loop && event.opcode == 0xC8) ||
          (event.offset != 0 && jumpTargets.count(event.offset) != 0) ||
          jumpTargets.count(static_cast<std::uint32_t>(i)) != 0) {
        // Force an explicit 0xA5 before the first note inside a loop/jump target so loop 2+
        // never inherits the octave left active at the loop's end.
        octaveState = -1;
      }
      if (event.opcode == 0xA5 && event.operandBytes >= 1) {
        octaveState = event.raw[0] & 0x0F;
        rebuilt.push_back(event);
        continue;
      }
      if (event.category == Category::Note) {
        const int key = std::clamp(event.key, 0, 127);
        const int octave = key / 12;
        if (octave != octaveState) {
          Event set;
          set.tick = event.tick;
          set.opcode = 0xA5;
          set.operandBytes = 1;
          set.raw[0] = static_cast<std::uint8_t>(octave & 0x0F);
          set.operand = octave & 0x0F;
          set.category = Category::Control;
          set.mnemonic = "Octave";
          rebuilt.push_back(set);
          octaveState = octave;
          inserted = true;
          oldToNew[i] = static_cast<std::uint32_t>(rebuilt.size());
        }
        int durationIndex = event.opcode % 11;
        if (event.deltaTime > 0) {
          const auto table = deltaTimeTable();
          bool exact = false;
          std::int32_t bestSpan = 0;
          int bestIdx = -1;
          for (std::size_t k = 0; k < table.size(); ++k) {
            const std::int32_t d = static_cast<std::int32_t>(table[k]);
            if (d == event.deltaTime) {
              durationIndex = static_cast<int>(k);
              exact = true;
              break;
            }
            if (d <= event.deltaTime && d > bestSpan) {
              bestSpan = d;
              bestIdx = static_cast<int>(k);
            }
          }
          if (!exact && bestIdx >= 0) durationIndex = bestIdx;
        }
        event.opcode = static_cast<std::uint8_t>(
            std::clamp((key % 12) * 11 + durationIndex, 0, 0x83));
      }
      rebuilt.push_back(event);
    }
    const auto remap = [&oldToNew](std::uint32_t index) {
      return index < oldToNew.size() ? oldToNew[index] : index;
    };
    track.loopPoint = remap(track.loopPoint);
    track.loopEnd = remap(track.loopEnd);
    for (Event& event : rebuilt) {
      if (event.category == Category::Loop || event.category == Category::Jump) {
        event.target = remap(event.target);
      }
    }
    track.events = std::move(rebuilt);
  }
  return inserted;
}

// ONE PASS OF THE IMAGE-LESS LAYOUT. Split out of the public entry point so the V1_0 size-field
// fallback can run the identical pipeline twice: with the octave state, then without it when the
// correct-octave bytes do not fit VERSION_1_0's 16-bit size field.
void layoutPipeline(Sequence& seq, bool withOctaveState) {
  normaliseInitialStateBlock(seq);
  // The octave state is part of the V1_0 byte layout: without it an absolute-key model plays in octave 0.
  if (withOctaveState) (void)insertOctaveStateFromKeys(seq);

  // THE TRACK BITMASK IS THE TRACK COUNT, and an imported NES model never sets it. `encode` writes
  // `seq.trackBits` into the header at 0x10 (akao_encode.cpp:187) and every consumer DERIVES the track
  // count from it with `std::popcount`, skipping any candidate whose mask is empty (akao_seq.cpp:681-684).
  // Left unset, the exported sequence declared ZERO tracks: the bytes were present, correctly placed and
  // individually valid, and NO reader could find them - which is exactly the "NoSequence" the PSF export
  // produced, and why this belongs here rather than with the caller.
  seq.trackBits = 0;
  for (std::size_t i = 0; i < seq.tracks.size(); ++i) {
    seq.trackBits |= 1ull << i;
  }

  // EVERY TRACK MUST END WITH THE AKAO TERMINATOR, byte 0xA0. Two things are true of an imported NES
  // model and both leave a track unterminated: the landing records the ROM's own `$FF` in the End event's
  // `opcode` for traceability (so the encoded byte is not 0xA0), and a track whose walk stopped at the
  // song's cycle never sees `$FF` at all, so it has no End event. Either way the encoder wrote a stream
  // that a reader walks straight past the sequence end with — measured as
  // "TrackOutOfRange: track 1 ran past the sequence end at 1999", which is what the PSF export then
  // produced once the track mask let the sequence be found at all.
  for (Track& track : seq.tracks) {
    if (track.events.empty() || track.events.back().category != Category::End) {
      Event end;
      end.category = Category::End;
      end.mnemonic = "End";
      end.opcode = 0xA0;
      end.operandBytes = 0;
      // THE END BYTE BELONGS AT THE TRACK'S END, NOT AT TICK 0. Left at the default it was the LAST
      // event in the list sitting at tick 0, so the re-grid's cursor clamp pushed it forward by the
      // whole song - and that single artifact then dominated the diagnostic: measured on FF3 song 42
      // every one of the five tracks reported `moved=1 large=1 worst=<its full length>`, and tracks 3,
      // 4 and 5 reported NOTHING ELSE. A terminator has no time of its own, so placing it where the
      // track already ends is both more truthful and removes the false "worst shift = 6268 ticks".
      end.tick = track.events.empty() ? 0 : track.events.back().tick;
      track.events.push_back(end);
    } else {
      track.events.back().opcode = 0xA0;
      track.events.back().operandBytes = 0;
    }
  }

  // THE RE-GRID, THEN THE TIMING BYTES, THEN THE OFFSETS - in that order, because each changes the
  // next: the re-grid decides what ticks are writable, the filler writes the gaps between them and
  // changes the event count, and the offsets are derived from the event count.
  RegridReport regrid;
  for (Track& track : seq.tracks) {
    RegridReport perTrack;
    regridTrackToWritableTicks(track, &perTrack);
    // WHICH TRACK OWNS THE SHIFT, PERMANENTLY. `moved`/`movedMaterially` are summed over every track
    // and both passes, so one alarming total says nothing about which track to look at - and two rounds
    // were spent forming hypotheses about the wrong one. This split is what found the real answer: an
    // `End` event left at tick 0 made every track report `moved=1 large=1 worst=<its full length>`, and
    // tracks 3, 4 and 5 reported nothing else at all. A per-track line costs nothing and is emitted
    // only when a track actually moved.
    if (perTrack.moved != 0) {
      char split[224];
      std::snprintf(split, sizeof(split),
                    "re-grid track with %zu event(s): moved %zu (pass 1 %zu, pass 2 %zu), %zu by more "
                    "than half a second, worst %d tick(s)",
                    track.events.size(), perTrack.moved, perTrack.pass1Moved, perTrack.pass2Moved,
                    perTrack.movedMaterially, perTrack.worstShift);
      seq.diagnostics.push_back(split);
    }
    regrid.moved += perTrack.moved;
    regrid.movedMaterially += perTrack.movedMaterially;
    regrid.worstShift = std::max(regrid.worstShift, perTrack.worstShift);
    regrid.pass1Moved += perTrack.pass1Moved;
    regrid.pass1Materially += perTrack.pass1Materially;
    regrid.pass1Worst = std::max(regrid.pass1Worst, perTrack.pass1Worst);
    regrid.pass2Moved += perTrack.pass2Moved;
    regrid.pass2Materially += perTrack.pass2Materially;
    regrid.pass2Worst = std::max(regrid.pass2Worst, perTrack.pass2Worst);
    regrid.coarsenedRuns += perTrack.coarsenedRuns;
  }
  if (regrid.moved != 0) {
    // TALLIED, NOT HIDDEN. The re-grid is a real change to the exported timing - the model's own
    // ticks are finer than the delta stream can write - so the numbers are part of the sequence's
    // diagnostics rather than something a reader has to infer from the bytes. The millisecond figure
    // uses the FF3 import's own frame law: 2 master ticks per NES frame at 165 BPM is 7.58 ms, which
    // is what `nes_to_akao.cpp`'s tempo constant produces.
    constexpr double kMsPerMasterTickAtNesFrameLaw = 7.58 / 2.0;
    const double worstMs = static_cast<double>(regrid.worstShift) * kMsPerMasterTickAtNesFrameLaw;
    // THE COUNT THAT MATTERS IS THE AUDIBLE ONE, so both are reported. `worstMs` is a single event's
    // largest move and used to read alarmingly (23.7 s on FF3 song 42) because a control run was
    // resampled across a whole note; that resample is gone (see the note in
    // `regridTrackToWritableTicks`), so what remains is the one move the format forces - a control
    // closer than three ticks to its note's start, pushed to the third tick - which is one master tick,
    // 3.8 ms, and is counted per event here.
    char detail[448];
    std::snprintf(detail, sizeof(detail),
                  "the image-less model's ticks are finer than AKAO's delta table (no 1-, 2- or "
                  "5-tick wait exists), so %zu event tick(s) were moved to reach a writable spacing - "
                  "%zu of them by more than half a second (pass 1 cursor clamp: %zu moved / %zu large / "
                  "worst %d ticks; in-note near-start steps: %zu moved / %zu large / worst %d ticks), "
                  "the largest by %.1f ms; no event was dropped, every note keeps its span, and the "
                  "track's end tick is unchanged",
                  regrid.moved, regrid.movedMaterially, regrid.pass1Moved, regrid.pass1Materially,
                  regrid.pass1Worst, regrid.pass2Moved, regrid.pass2Materially, regrid.pass2Worst,
                  worstMs);
    seq.diagnostics.push_back(detail);
  }

  std::vector<std::vector<std::uint32_t>> indexOfEvent;
  indexOfEvent.reserve(seq.tracks.size());
  for (std::size_t trackIndex = 0; trackIndex < seq.tracks.size(); ++trackIndex) {
    Track& track = seq.tracks[trackIndex];
    std::vector<std::uint32_t> indexMap;
    const char* why = nullptr;
    std::size_t nearStartRepaired = 0;
    std::size_t gatesCut = 0;
    std::size_t attacksDropped = 0;
    if (!insertTimingFiller(track, indexMap, &why, &nearStartRepaired, &gatesCut, &attacksDropped)) {
      // MARKED SO IT CANNOT BE MISTAKEN FOR AN INFORMATIONAL NOTE. The model's own ticks could not be
      // reached from the byte stream, so this track is being written WITHOUT timing bytes and will play
      // at the wrong time. The caller turns a leading "WARNING: " into a visible warning rather than
      // another line of provenance - losing this distinction is what let the FF3 decay stay broken
      // behind a successful-looking export.
      seq.diagnostics.push_back(
          std::string("WARNING: an image-less track's timing could not be encoded: ") + why +
          " (the model's own ticks cannot be reached from the byte stream, so the export would "
          "play at the wrong time)");
      indexMap.clear();
      indexMap.resize(track.events.size());
      for (std::size_t i = 0; i < indexMap.size(); ++i) {
        indexMap[i] = static_cast<std::uint32_t>(i);
      }
    } else if (nearStartRepaired != 0 || gatesCut != 0 || attacksDropped != 0) {
      // COUNTED, NOT SILENT. These are the note-start controls the hub puts on the note's own tick
      // (`nearStartRepaired`: each ends its note at tick 3 and lands there), the overlapping gates a
      // monophonic track cannot hold (`gatesCut`: each cut at the next attack) and the attacks whose
      // step is 1 or 2 ticks, which no byte arrangement can place (`attacksDropped`). The audio cost is
      // one 22 ms step at the FF7 tempo law; the alternative measured on Mario 64 was a track rushing
      // 2.4x-4.2x because the whole track lost its timing bytes.
      char repaired[256];
      std::snprintf(repaired, sizeof(repaired),
                    "track %zu: %zu note-start control(s) moved to the note's third tick, %zu overlapping "
                    "gate(s) cut at the next attack, %zu attack(s) dropped (a 1- or 2-tick step has no "
                    "wait in the delta table)",
                    trackIndex + 1, nearStartRepaired, gatesCut, attacksDropped);
      seq.diagnostics.push_back(repaired);
    }
    indexOfEvent.push_back(std::move(indexMap));
  }

  const std::uint32_t tableBytes =
      static_cast<std::uint32_t>(seq.tracks.size()) * kTrackPointerSize;
  std::uint32_t cursor = kTrackPointerTable + tableBytes;
  std::vector<std::vector<std::uint32_t>> byteOffsetOfEvent;
  byteOffsetOfEvent.reserve(seq.tracks.size());
  for (Track& track : seq.tracks) {
    std::vector<std::uint32_t> map;
    map.reserve(track.events.size());
    track.offset = cursor;
    for (Event& event : track.events) {
      map.push_back(cursor);
      event.offset = cursor;
      cursor += 1u + static_cast<std::uint32_t>(event.operandBytes);
    }
    byteOffsetOfEvent.push_back(std::move(map));
  }
  seq.length = cursor;
  seq.size = static_cast<std::uint16_t>(cursor >= 0x10 ? cursor - 0x10 : 0);
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    Track& track = seq.tracks[t];
    const std::vector<std::uint32_t>& map = byteOffsetOfEvent[t];
    const std::vector<std::uint32_t>& indices = indexOfEvent[t];
    const auto eventOffset = [&indices](std::uint32_t index, std::uint32_t fallback) {
      return index < indices.size() ? indices[index] : fallback;
    };
    track.loopPoint = eventOffset(track.loopPoint, 0);
    track.loopEnd = eventOffset(track.loopEnd, 0);
    if (track.loopPoint < map.size()) track.loopPoint = map[track.loopPoint];
    if (track.loopEnd < map.size()) track.loopEnd = map[track.loopEnd];
    for (Event& event : track.events) {
      if (event.category == Category::Loop || event.category == Category::Jump) {
        const std::uint32_t mapped = eventOffset(event.target, event.target);
        event.target = mapped < map.size() ? map[mapped] : mapped;
      }
    }
  }
}

void compactImageLessSequenceForV1Budget(Sequence& seq, int level) {
  auto isDedupOp = [](std::uint8_t op) noexcept {
    return op == 0xA3 || op == 0xA8 || op == 0xAA || op == 0xD8;
  };
  auto isLevelOp = [](std::uint8_t op) noexcept {
    return op == 0xA3 || op == 0xA8;
  };
  auto isAdsrOp = [](std::uint8_t op) noexcept {
    return (op >= 0xAD && op <= 0xB2) || op == 0xB7 || op == 0xBB || op == 0xBF;
  };
  const auto table = deltaTimeTable();

  for (Track& track : seq.tracks) {
    const std::size_t n = track.events.size();
    if (n == 0) continue;

    std::vector<bool> protectedIdx(n, false);
    if (track.loopPoint != 0 && track.loopPoint < n) protectedIdx[track.loopPoint] = true;
    if (track.loopEnd != 0 && track.loopEnd < n) protectedIdx[track.loopEnd] = true;
    for (std::size_t i = 0; i < n; ++i) {
      const Event& ev = track.events[i];
      if (ev.category == Category::Loop || ev.category == Category::Jump ||
          ev.category == Category::Tempo || ev.category == Category::Meter ||
          ev.category == Category::End) {
        protectedIdx[i] = true;
        if ((ev.category == Category::Loop || ev.category == Category::Jump) &&
            ev.target < n) {
          protectedIdx[ev.target] = true;
        }
      }
    }

    std::set<std::int32_t> noteTicks;
    std::set<std::int32_t> progTicks;
    std::vector<std::pair<std::int32_t, std::int32_t>> noteSpans;
    for (std::size_t i = 0; i < n; ++i) {
      const Event& ev = track.events[i];
      if (ev.category == Category::Note) {
        noteTicks.insert(ev.tick);
        std::int32_t span = std::max(ev.deltaTime, ev.duration);
        for (std::size_t j = i + 1; j < n; ++j) {
          const Event& nxt = track.events[j];
          if (nxt.category == Category::Note || nxt.category == Category::Rest ||
              nxt.category == Category::End) {
            break;
          }
          if (nxt.category == Category::Tie) {
            span += std::max(nxt.deltaTime, nxt.duration);
          }
        }
        if (span > 0) noteSpans.emplace_back(ev.tick, ev.tick + span);
      } else if (ev.opcode == 0xA1) {
        progTicks.insert(ev.tick);
      }
    }
    auto isMidNote = [&](std::int32_t tick) -> bool {
      if (noteTicks.count(tick) != 0) return false;
      for (const auto& [st, en] : noteSpans) {
        if (tick > st && tick < en) return true;
        if (st > tick) break;
      }
      return false;
    };

    std::vector<bool> keep(n, true);
    // Drop same-tick duplicate dedup controls (keep last value at that tick).
    for (std::size_t i = 0; i < n; ++i) {
      const Event& ev = track.events[i];
      if (protectedIdx[i] || !isDedupOp(ev.opcode) || ev.operandBytes == 0) continue;
      for (std::size_t j = i + 1; j < n; ++j) {
        const Event& nxt = track.events[j];
        if (nxt.tick != ev.tick) break;
        if (nxt.opcode == ev.opcode && nxt.operandBytes > 0) {
          keep[i] = false;
          break;
        }
      }
    }

    int lastVal[256];
    std::int32_t lastTick[256];
    std::fill(std::begin(lastVal), std::end(lastVal), -1);
    std::fill(std::begin(lastTick), std::end(lastTick), -100000);

    std::vector<Event> rebuilt;
    std::vector<std::uint32_t> oldToNew(n, 0);
    rebuilt.reserve(n);

    for (std::size_t i = 0; i < n; ++i) {
      oldToNew[i] = static_cast<std::uint32_t>(rebuilt.size());
      if (!keep[i]) continue;
      Event ev = track.events[i];
      if (protectedIdx[i]) {
        std::fill(std::begin(lastVal), std::end(lastVal), -1);
        std::fill(std::begin(lastTick), std::end(lastTick), -100000);
        rebuilt.push_back(std::move(ev));
        continue;
      }
      if (ev.operandBytes > 0 && isDedupOp(ev.opcode)) {
        const std::uint8_t op = ev.opcode;
        const int val = static_cast<int>(ev.raw[0]);
        const bool midNote = isMidNote(ev.tick);
        if (lastVal[op] == val) continue;
        if (level >= 3 && isLevelOp(op) && midNote) continue;
        if (level >= 2 && op == 0xD8 && val != 0 && midNote) continue;
        if (level >= 1 && isLevelOp(op) && midNote && lastVal[op] >= 0) {
          const int minStep = (level >= 2) ? 8 : 4;
          const int minGap = (level >= 2) ? 12 : 6;
          if (std::abs(val - lastVal[op]) < minStep || (ev.tick - lastTick[op]) < minGap) {
            continue;
          }
        }
        lastVal[op] = val;
        lastTick[op] = ev.tick;
      } else if (level >= 3 && isAdsrOp(ev.opcode) && progTicks.count(ev.tick) != 0) {
        continue;
      } else if (level >= 4 && ev.category == Category::Note) {
        // Collapse immediately following unprotected Tie chunks into one Note <= totalSpan
        // (preserving note-off rest gaps, never rounding UP past totalSpan).
        std::int32_t totalSpan = spanOfOwnTime(ev);
        std::size_t consumeEnd = i + 1;
        while (consumeEnd < n && !protectedIdx[consumeEnd] &&
               track.events[consumeEnd].category == Category::Tie) {
          totalSpan += spanOfOwnTime(track.events[consumeEnd]);
          ++consumeEnd;
        }
        if (consumeEnd > i + 1 && totalSpan > 0) {
          int bestIdx = -1;
          std::int32_t bestSpan = 0;
          for (std::size_t k = 0; k < table.size(); ++k) {
            const std::int32_t d = static_cast<std::int32_t>(table[k]);
            if (d <= totalSpan && d > bestSpan) {
              bestSpan = d;
              bestIdx = static_cast<int>(k);
            }
          }
          if (bestIdx >= 0) {
            ev.opcode = static_cast<std::uint8_t>((ev.opcode - (ev.opcode % 11)) + bestIdx);
            ev.deltaTime = bestSpan;
            ev.duration = bestSpan;
            for (std::size_t c = i + 1; c < consumeEnd; ++c) {
              oldToNew[c] = static_cast<std::uint32_t>(rebuilt.size());
            }
            i = consumeEnd - 1;
          }
        }
      }
      rebuilt.push_back(std::move(ev));
    }

    if (rebuilt.size() != n) {
      const auto remap = [&oldToNew, sz = rebuilt.size()](std::uint32_t idx) -> std::uint32_t {
        if (idx < oldToNew.size()) return oldToNew[idx];
        return static_cast<std::uint32_t>(sz > 0 ? sz - 1 : 0);
      };
      if (track.loopPoint != 0) track.loopPoint = remap(track.loopPoint);
      if (track.loopEnd != 0) track.loopEnd = remap(track.loopEnd);
      for (Event& ev : rebuilt) {
        if (ev.category == Category::Loop || ev.category == Category::Jump) {
          ev.target = remap(ev.target);
        }
      }
      track.events = std::move(rebuilt);
    }
  }
}

void layoutImageLessSequence(Sequence& seq) {
  // THE V1_0 SIZE FIELD IS 16 BITS, and the correct-octave layout of a converted song can be
  // larger than it (0x1000F = 65,551 bytes total: 0x10 header + 0xFFFF size). First try the
  // untouched layout; if it overflows, apply progressive compaction while preserving octaves.
  // Only drop octaves as a last resort if even level-4 compaction still overflows.
  const Sequence beforeOctaves = seq;
  layoutPipeline(seq, true);
  if (seq.length <= 0x1000Full) return;

  const std::uint32_t initialLength = seq.length;
  for (int level = 0; level <= 4; ++level) {
    seq = beforeOctaves;
    compactImageLessSequenceForV1Budget(seq, level);
    layoutPipeline(seq, true);
    if (seq.length <= 0x1000Full) {
      seq.diagnostics.push_back(
          "FF7 sequence size fit: compacted level " + std::to_string(level) + " (" +
          std::to_string(initialLength) + " -> " + std::to_string(seq.length) +
          " bytes, octaves preserved)");
      return;
    }
  }

  seq = beforeOctaves;
  compactImageLessSequenceForV1Budget(seq, 4);
  layoutPipeline(seq, false);
  seq.diagnostics.push_back(
      "octave state not emitted for the FF7 target: the correct-octave layout is larger than "
      "VERSION_1_0's 16-bit size field (65,535 bytes), so this file's notes play in the wrong octave; "
      "the FF9 target carries octaves in its own encoder and is the lossless choice for this song");
}


Result<std::vector<std::uint8_t>> encode(const Sequence& seq, EncodeReport* report) {
  // THE TRACKER FILTER IS DROPPED BY NAME (2026-11-28). `akao_seq.h` states the rule and this is where it is
  // enforced: `0xE1`/`0xE2` are the model's tracker-filter commands - Impulse Tracker's Zxx/IFC-IFR and
  // Conker's CC34/CC33 - and AKAO has no per-voice filter, so a real AKAO file's `0xE1` is something else.
  // Writing them would put bytes into an AKAO stream the format does not define, so they are removed from a COPY
  // of the document (only when one exists; every song that carries none skips the copy) and the number dropped is
  // reported.
  std::size_t filterEvents = 0;
  for (const Track& track : seq.tracks) {
    for (const Event& event : track.events) {
      if (isFilterEvent(event)) ++filterEvents;
    }
  }
  Sequence filtered;
  const Sequence* source = &seq;
  if (filterEvents > 0) {
    filtered = seq;
    for (Track& track : filtered.tracks) {
      auto& events = track.events;
      events.erase(std::remove_if(events.begin(), events.end(),
                                  [](const Event& event) { return isFilterEvent(event); }),
                   events.end());
    }
    source = &filtered;
  }
  auto g = geometry(*source);
  if (!g.ok()) return fail<std::vector<std::uint8_t>>(g.error.code, g.error.detail, g.error.offset);
  auto result = emit(*source, g.value, nullptr, {}, report);
  if (result.ok() && report != nullptr) report->droppedFilterEvents = filterEvents;
  return result;
}

Result<std::vector<ByteRange>> measure(const Sequence& seq) {
  auto g = geometry(seq);
  if (!g.ok()) return fail<std::vector<ByteRange>>(g.error.code, g.error.detail, g.error.offset);

  auto claimed = claimedMask(seq, g.value.length, g.value.tableBytes);
  if (!claimed.ok()) {
    return fail<std::vector<ByteRange>>(claimed.error.code, claimed.error.detail,
                                       claimed.error.offset);
  }

  std::vector<ByteRange> ranges;
  std::uint32_t at = g.value.eventFirst;
  while (at < g.value.length) {
    if (claimed.value[at] != 0) {
      ++at;
      continue;
    }
    const std::uint32_t begin = at;
    while (at < g.value.length && claimed.value[at] == 0) ++at;
    ranges.push_back(ByteRange{begin, at});
  }
  return Result<std::vector<ByteRange>>{std::move(ranges), Error{}};
}

Result<std::vector<std::uint8_t>> encodePreservingSource(const Sequence& seq,
                                                         const SourceOverlay& overlay,
                                                         EncodeReport* report) {
  auto g = geometry(seq);
  if (!g.ok()) return fail<std::vector<std::uint8_t>>(g.error.code, g.error.detail, g.error.offset);

  auto claimed = claimedMask(seq, g.value.length, g.value.tableBytes);
  if (!claimed.ok()) {
    return fail<std::vector<std::uint8_t>>(claimed.error.code, claimed.error.detail,
                                           claimed.error.offset);
  }
  auto fromOverlay = overlaySlots(g.value, overlay, claimed.value);
  if (!fromOverlay.ok()) {
    return fail<std::vector<std::uint8_t>>(fromOverlay.error.code, fromOverlay.error.detail,
                                           fromOverlay.error.offset);
  }
  return emit(seq, g.value, &overlay, fromOverlay.value, report);
}

Result<Diff> verifyEncode(const Sequence& seq, const SourceOverlay& overlay,
                          std::span<const std::uint8_t> original) {
  auto encoded = encodePreservingSource(seq, overlay);
  if (!encoded.ok()) {
    return fail<Diff>(encoded.error.code, encoded.error.detail, encoded.error.offset);
  }

  if (seq.offset > original.size() || seq.length > original.size() - seq.offset) {
    return fail<Diff>(Code::TrackOutOfRange,
                      "the sequence records offset " + std::to_string(seq.offset) + " and length " +
                          std::to_string(seq.length) + ", which does not fit in " +
                          std::to_string(original.size()) + " byte(s) of image",
                      seq.offset);
  }

  const std::uint8_t* source = original.data() + seq.offset;
  Diff diff;
  if (encoded.value.size() != seq.length) {
    diff.equal = false;
    diff.offset = std::min(encoded.value.size(), static_cast<std::size_t>(seq.length));
    return Result<Diff>{diff, Error{}};
  }
  for (std::size_t i = 0; i < encoded.value.size(); ++i) {
    if (encoded.value[i] != source[i]) {
      diff.equal = false;
      diff.offset = i;
      diff.expected = source[i];
      diff.actual = encoded.value[i];
      return Result<Diff>{diff, Error{}};
    }
  }
  return Result<Diff>{diff, Error{}};
}

Result<bool> checkDerivable(const Sequence& seq) {
  auto g = geometry(seq);
  if (!g.ok()) return fail<bool>(g.error.code, g.error.detail, g.error.offset);

  for (std::size_t i = 0; i < seq.tracks.size(); ++i) {
    const Track& track = seq.tracks[i];
    const std::uint32_t entry =
        kTrackPointerTable + static_cast<std::uint32_t>(i) * kTrackPointerSize;
    const std::uint32_t base = entry + static_cast<std::uint32_t>(kTrackPointerSize);

    if (track.offset < g.value.eventFirst || track.offset >= g.value.length) {
      return fail<bool>(Code::CorruptHeader,
                        "track " + std::to_string(i + 1) + " offset 0x" + hex(track.offset, 6) +
                            " is outside the event region",
                        entry);
    }
    const std::uint32_t relative = track.offset - base;
    if (relative > 0xFFFFu) {
      return fail<bool>(Code::CorruptHeader,
                        "track " + std::to_string(i + 1) +
                            " needs a relative pointer wider than 16 bits",
                        entry);
    }
    // Reading the pointer back through the documented formula must land on the same address.
    const std::uint8_t lo = static_cast<std::uint8_t>(relative & 0xFF);
    const std::uint8_t hi = static_cast<std::uint8_t>((relative >> 8) & 0xFF);
    const std::uint32_t recomputed =
        base + (static_cast<std::uint32_t>(lo) | (static_cast<std::uint32_t>(hi) << 8));
    if (recomputed != track.offset) {
      return fail<bool>(Code::CorruptHeader,
                        "track " + std::to_string(i + 1) + " pointer does not round-trip", entry);
    }

    // Contiguity: a tracing walk consumes opcode + operandBytes per event with no gaps.
    for (std::size_t k = 0; k < track.events.size(); ++k) {
      const Event& e = track.events[k];
      if (e.operandBytes > e.raw.size()) {
        return fail<bool>(Code::CorruptHeader, "event with more than 3 operand bytes", e.offset);
      }
      const std::uint32_t span = 1u + e.operandBytes;
      if (e.offset + span > g.value.length) {
        return fail<bool>(Code::CorruptHeader,
                          "track " + std::to_string(i + 1) + ": event at 0x" + hex(e.offset, 6) +
                              " runs past the sequence",
                          e.offset);
      }
      if (k != 0) {
        const Event& previous = track.events[k - 1];
        if (e.offset != previous.offset + 1u + previous.operandBytes) {
          return fail<bool>(Code::CorruptHeader,
                            "track " + std::to_string(i + 1) + ": event at 0x" + hex(e.offset, 6) +
                                " is not contiguous with the one at 0x" + hex(previous.offset, 6),
                            e.offset);
        }
      }
    }
  }
  return Result<bool>{true, Error{}};
}

}  // namespace akseq::codec::akao
