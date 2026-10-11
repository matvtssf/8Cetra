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
#include <cstring>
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

// WHY AN EXPORTED SEQUENCE NEEDS AN INITIAL-STATE BLOCK, MEASURED RATHER THAN ASSUMED.
//
// A converted sequence is played by the real PS1 AKAO driver, and that driver does not trust the
// sequence to be well-formed: it looks for the song's initial state - Tempo (0xE8), TimeSignature
// (0xFD, timebase then beats) and Measure (0xFE) - near the top of the first track, and until it
// finds a consistent trio it does not play the sequence at all. The independent PSF player's own
// detector (`psf2_provider_audacious.cc`, audacious_akao_initial_state_from_track) applies the same
// rule, and it is the rule that made every NES export report `akao_detected=false`:
//
//   kickfix.minipsf   early track @0x1D001E: missing meter,measure   -> rejected
//   ff4_rb2.minipsf   early track @0x1D0024: tempo/meter/measure      -> DETECTED
//   normal_export     early track @0x1D0040: tempo/meter/measure      -> DETECTED
//
// (Measured with scratch/nes/akao_detect_replica.py, a byte-faithful port of that detector, run on
// the RAM image the PSF itself supplies.) The NES landing emits the Tempo (nes_to_akao.cpp:349) but
// no TimeSignature and no Measure, because the repo's model had no event for them: this app's own
// `song_edit.cpp` says so plainly - "the sequence declares no 0xFD TimeSignature event".
//
// So the block is laid down here, at the one place that gives an image-less sequence its byte
// layout, and only when the model does not already carry one (a decoded fixture that already has
// its own is untouched). Consecutive bytes keep the trio inside the driver's 64-byte consistency
// window, and 48 ticks per beat is this repo's own PPQN (`kPpqn`), which is what the reference
// exports carry. 4/4 is the reference's own meter; a source that states another time signature
// keeps its own 0xFD event and this block is not added at all.
void ensureInitialStateBlock(Sequence& seq) {
  if (seq.tracks.empty()) return;
  Track& first = seq.tracks.front();
  for (const Event& event : first.events) {
    if (event.opcode == 0xFD || event.opcode == 0xFE) return;
  }

  const auto makeEvent = [](std::uint8_t opcode, const char* mnemonic, Category category,
                            std::uint8_t a, std::uint8_t b, std::uint8_t operands) {
    Event event;
    event.opcode = opcode;
    event.mnemonic = mnemonic;
    event.category = category;
    event.operandBytes = operands;
    event.raw[0] = a;
    event.raw[1] = b;
    return event;
  };

  std::vector<Event> block;
  block.reserve(2);
  block.push_back(makeEvent(0xFD, "TimeSignature", Category::Meter,
                            static_cast<std::uint8_t>(kPpqn), 4u, 2u));
  block.push_back(makeEvent(0xFE, "Measure", Category::Meter, 1u, 0u, 1u));
  first.events.insert(first.events.begin(), block.begin(), block.end());
}

}  // namespace

void layoutImageLessSequence(Sequence& seq) {
  ensureInitialStateBlock(seq);

  // THE TRACK BITMASK IS THE TRACK COUNT, and an imported NES model never sets it. `encode` writes
  // `seq.trackBits` into the header at 0x10 (akao_encode.cpp:187) and every consumer DERIVES the track
  // count from it with `std::popcount`, skipping any candidate whose mask is empty (akao_seq.cpp:681-684).
  // Left unset, the exported sequence declared ZERO tracks: the bytes were present, correctly placed and
  // individually valid, and NO reader could find them - which is exactly the "NoSequence" the PSF export
  // produced, and why this belongs here rather than with the caller.
  seq.trackBits = 0;
  for (std::size_t i = 0; i < seq.tracks.size(); ++i) {
    seq.trackBits |= 1u << i;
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
      track.events.push_back(end);
    } else {
      track.events.back().opcode = 0xA0;
      track.events.back().operandBytes = 0;
    }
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
    if (track.loopPoint < map.size()) track.loopPoint = map[track.loopPoint];
    if (track.loopEnd < map.size()) track.loopEnd = map[track.loopEnd];
    for (Event& event : track.events) {
      if ((event.category == Category::Loop || event.category == Category::Jump) &&
          event.target < map.size()) {
        event.target = map[event.target];
      }
    }
  }
}

Result<std::vector<std::uint8_t>> encode(const Sequence& seq, EncodeReport* report) {
  auto g = geometry(seq);
  if (!g.ok()) return fail<std::vector<std::uint8_t>>(g.error.code, g.error.detail, g.error.offset);
  return emit(seq, g.value, nullptr, {}, report);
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
