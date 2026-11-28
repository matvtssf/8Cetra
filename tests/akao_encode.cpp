// Akao Sequencer — gate G2: AKAO codec round-trip (decode -> encode -> identical bytes).
//
// Gate definition: docs/04-verification-and-testing.md 4.2 (G2), roadmap M5.
//   For every song: load -> resolve `_lib` -> flatten -> decode the AKAO sequence -> re-encode ->
//   the re-encoded bytes are IDENTICAL to the original sequence bytes (the slice of the flattened
//   image at seq.offset with length seq.length).
//
// WHAT THE GATE FOUND — read this before reading a green as "the decoder models every byte"
//
// The decoder's walk is a *single path*: it takes one arm of each conditional branch and stops at
// the first address it has already visited. Measured over the 90-song fixture set:
//
//   ~77% of the sequence bytes are event-determined — reproduced from the model alone, byte for
//   byte, including packed and signed operands (no re-derivation, so no lossy step);
//   ~23% are bytes no decoded event claims. They are **not padding**: they are AKAO code the
//   format's own control-flow rules reach (computed branch destinations `EE`/`EF`/`F0`/`F1` and
//   their fall-through), sitting in alternate paths and repeated loop bodies the trace never
//   visits. A small residue is structural — the per-track index table in `[0x18, first track)`.
//
// So a decoded `Sequence` does not determine every byte of the image, and no encoder can fix that:
// the bytes are simply not in the model. The gate therefore asserts exactly what is true and marks
// the gap loudly rather than papering over it:
//
//   1. BYTE-EXACTNESS. `measure()` computes the unclaimed ranges from the model; they are declared
//      as a `SourceOverlay`; `encodePreservingSource` re-emits and the result must equal the
//      original byte for byte. A source overlay can never overwrite a byte an event determines,
//      so a decoding regression cannot hide behind the copy.
//   2. PER-SONG COVERAGE, printed for every song, with a floor so a regression in the walk fails
//      instead of passing quietly. Raising the floor is how closing the decoder gap gets locked in.
//   3. NON-VACUITY. The fixture-free checks above falsify the gate on purpose: a mutated operand
//      and a mutated opcode must both produce a first-difference at the right offset.
//
// Closing the ~23% is decoder work (follow every control-flow transfer rather than one path), not
// encoder work, and it is reported as such in the gate output.
//
// OUTPUT DISCIPLINE. This gate must still say where it died if it dies (docs/04 4.5). Every line
// is flushed, and `main` switches stdout to line buffering before anything else runs, because a
// redirected stdout is block-buffered and an access violation would otherwise discard the whole log.
//
// Exit codes, matching the other gates:
//   0  every song byte-exact, the coverage floor holds, and the fixture-free checks pass
//   1  at least one failure (reported with the song and the first differing byte)
//   3  fixtures absent — CTest reports SKIP, which is never a pass (docs/04 4.5)

#include "akseq/base/debug_env.h"
#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

// AUDIT 04 T-16: the fixture directory came from an optional compile definition, so a configure that dropped
// it produced a test whose only fixture path was the empty string. Fail at compile time instead.
#ifndef AKSEQ_FIXTURE_DIR
#error "AKSEQ_FIXTURE_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace fs = std::filesystem;
namespace akao = akseq::codec::akao;
using akseq::base::Code;

namespace {

int g_pass = 0;
int g_fail = 0;

// CMake passes the fixture directory in; a bare command-line build falls back to the conventional
// location so the gate can still be run by hand without reconfiguring.
#ifdef AKSEQ_FIXTURE_DIR
std::string g_fixtureDir = AKSEQ_FIXTURE_DIR;
#else
std::string g_fixtureDir = "FF7PSF";
#endif

// Aggregate model coverage measured on the FF7 fixture set when this gate was written: 77.2%.
// The floor sits below the measurement so ordinary model growth never trips it, while a regression
// that stops the walk reaching a whole region does. Raise it as the decoder gap closes.
constexpr int kModelCoverageFloorPercent = 70;

// Line-buffered stdout plus a hard flush after every logical step: a crash must still show how far
// the gate got. (Lesson recorded in docs/04 4.5/4.8.)
void say(const char* text) {
  std::fputs(text, stdout);
  std::fflush(stdout);
}

void pass(const std::string& what) {
  ++g_pass;
  std::printf("  [ ok ] %s\n", what.c_str());
  std::fflush(stdout);
}

void fail(const std::string& what, const std::string& why) {
  ++g_fail;
  std::printf("  [FAIL] %s -- %s\n", what.c_str(), why.c_str());
  std::fflush(stdout);
}

std::string hex(std::uint32_t value, int width) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "0x%0*X", width, value);
  return buf;
}

std::string lowered(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

// ---------------------------------------------------------------------------
// Synthetic sequences: hand-built bytes whose structure is known independently
// of the encoder, so the encoder is checked against arithmetic, not against
// itself. Also the only way this gate can be falsified without fixtures.
// ---------------------------------------------------------------------------

struct TrackBytes {
  std::vector<std::uint8_t> bytes;
};

// Build a VERSION_1_0 sequence exactly as docs/02 2.16 describes it: header, one relative pointer
// per track, then the track bytes back to back.
std::vector<std::uint8_t> buildSequence(std::uint16_t id, std::uint16_t reverb,
                                        const std::array<std::uint8_t, 6>& timestamp,
                                        const std::vector<TrackBytes>& tracks) {
  const std::uint32_t trackCount = static_cast<std::uint32_t>(tracks.size());
  // Track i's pointer entry is at 0x14 + i*2, and its data is at entry + 2 + relative, so with
  // relative = 0 for the first track the first free byte is 0x14 + 2*trackCount.
  const std::uint32_t dataStart =
      akao::kTrackPointerTable + trackCount * static_cast<std::uint32_t>(akao::kTrackPointerSize);

  std::vector<std::uint8_t> image(dataStart, 0);
  image[0] = 'A';
  image[1] = 'K';
  image[2] = 'A';
  image[3] = 'O';
  image[4] = static_cast<std::uint8_t>(id & 0xFF);
  image[5] = static_cast<std::uint8_t>(id >> 8);
  image[8] = static_cast<std::uint8_t>(reverb & 0xFF);
  image[9] = static_cast<std::uint8_t>(reverb >> 8);
  std::memcpy(image.data() + 0x0A, timestamp.data(), timestamp.size());

  std::uint32_t cursor = dataStart;
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    const std::uint32_t entry =
        akao::kTrackPointerTable + static_cast<std::uint32_t>(i) * akao::kTrackPointerSize;
    const std::uint32_t base = entry + static_cast<std::uint32_t>(akao::kTrackPointerSize);
    const std::uint32_t relative = cursor - base;
    image[entry] = static_cast<std::uint8_t>(relative & 0xFF);
    image[entry + 1] = static_cast<std::uint8_t>((relative >> 8) & 0xFF);
    image.insert(image.end(), tracks[i].bytes.begin(), tracks[i].bytes.end());
    cursor += static_cast<std::uint32_t>(tracks[i].bytes.size());
  }

  const std::uint32_t bits = (1u << trackCount) - 1u;
  image[0x10] = static_cast<std::uint8_t>(bits & 0xFF);
  image[0x11] = static_cast<std::uint8_t>((bits >> 8) & 0xFF);
  image[0x12] = static_cast<std::uint8_t>((bits >> 16) & 0xFF);
  image[0x13] = static_cast<std::uint8_t>(bits >> 24);

  const std::uint16_t declared = static_cast<std::uint16_t>(image.size() - 0x10);
  image[6] = static_cast<std::uint8_t>(declared & 0xFF);
  image[7] = static_cast<std::uint8_t>(declared >> 8);
  return image;
}

const std::array<std::uint8_t, 6> kTimestamp{0x96, 0x12, 0x18, 0x22, 0x46, 0x34};

// An overlay with no ranges, for a sequence whose events already cover everything.
akao::SourceOverlay wholeOverlay(const akao::Sequence& seq, std::span<const std::uint8_t> image) {
  akao::SourceOverlay overlay;
  overlay.source = image;
  overlay.sourceOffset = seq.offset;
  return overlay;
}

// ---------------------------------------------------------------------------

void testSyntheticRoundTrip() {
  say("\n[synthetic] model-only round trip\n");
  // Track 1: Octave 4, note, note, End. Track 2: ProgramChange, Volume, note, End.
  TrackBytes t1{{0xA5, 0x04, 0x00, 0x16, 0xA0}};
  TrackBytes t2{{0xA1, 0x2A, 0xA3, 0x64, 0x53, 0xA0}};
  const std::vector<std::uint8_t> image = buildSequence(7, 3, kTimestamp, {t1, t2});

  auto decoded = akao::decode(image, 0x800110C0);
  if (!decoded.ok()) {
    fail("synthetic 2-track sequence decodes",
         std::string(akseq::base::codeName(decoded.error.code)) + ": " + decoded.error.detail);
    return;
  }
  const akao::Sequence& seq = decoded.value;
  pass("synthetic 2-track sequence decodes (" + std::to_string(seq.tracks.size()) + " tracks, " +
       std::to_string(image.size()) + " bytes)");

  akao::EncodeReport report{};
  auto encoded = akao::encode(seq, &report);
  if (!encoded.ok()) {
    fail("synthetic sequence re-encodes from the model alone",
         std::string(akseq::base::codeName(encoded.error.code)) + ": " + encoded.error.detail);
    return;
  }
  if (encoded.value != image) {
    fail("synthetic sequence re-encodes byte-exactly", "the bytes differ from the image built");
    return;
  }
  pass("synthetic sequence re-encodes byte-exactly from the model alone (" +
       std::to_string(report.ambiguousBytes) + " ambiguous)");

  // THE TRACKER FILTER IS DROPPED BY NAME (2026-11-28). `0xE1`/`0xE2` are the model's tracker-filter commands
  // (Impulse Tracker's Zxx/IFC-IFR, Conker's CC34/CC33) and AKAO has no per-voice filter, so the encoder must
  // not write them: a Conker or IT document exported to this format loses its filter and the report counts it.
  {
    akao::Sequence withFilter = seq;
    if (!withFilter.tracks.empty()) {
      akao::Event cutoff{};
      cutoff.tick = 0;
      cutoff.opcode = akao::kFilterCutoffOpcode;
      cutoff.category = akao::Category::Control;
      cutoff.operandBytes = 1;
      cutoff.raw[0] = 40;
      cutoff.operand = 40;
      withFilter.tracks[0].events.insert(withFilter.tracks[0].events.begin(), cutoff);
      akao::Event resonance{};
      resonance.tick = 0;
      resonance.opcode = akao::kFilterResonanceOpcode;
      resonance.category = akao::Category::Control;
      resonance.operandBytes = 1;
      resonance.raw[0] = 90;
      resonance.operand = 90;
      withFilter.tracks[0].events.insert(withFilter.tracks[0].events.begin(), resonance);
    }
    akao::EncodeReport filterReport{};
    auto withoutFilter = akao::encode(withFilter, &filterReport);
    if (!withoutFilter.ok()) {
      fail("a document carrying the tracker filter still encodes",
           std::string(akseq::base::codeName(withoutFilter.error.code)) + ": " + withoutFilter.error.detail);
    } else if (withoutFilter.value != image) {
      fail("and the emitted bytes are the filter-free sequence",
           std::to_string(withoutFilter.value.size()) + " bytes vs " + std::to_string(image.size()));
    } else if (filterReport.droppedFilterEvents != 2) {
      fail("the report counts the dropped commands",
           std::to_string(filterReport.droppedFilterEvents) + " != 2");
    } else {
      pass("the tracker filter is dropped by name (the export equals the filter-free sequence, report " +
           std::to_string(filterReport.droppedFilterEvents) + " dropped)");
    }
  }

  if (report.eventBytes + report.headerBytes + report.pointerTableBytes != image.size() ||
      report.preservedBytes != 0 || report.eventCoveragePercent() != 100) {
    fail("synthetic coverage accounting",
         "header + pointer table + event bytes != sequence length, or preserved bytes != 0");
  } else {
    pass("synthetic coverage accounting: header + pointer table + events == length, 100% events");
  }

  auto measured = akao::measure(seq);
  if (!measured.ok() || !measured.value.empty()) {
    fail("synthetic measure() finds no uncovered bytes",
         measured.ok() ? std::to_string(measured.value.size()) + " range(s)" : measured.error.detail);
  } else {
    pass("synthetic measure() finds no uncovered bytes");
  }

  auto derivable = akao::checkDerivable(seq);
  if (!derivable.ok()) {
    fail("synthetic checkDerivable",
         std::string(akseq::base::codeName(derivable.error.code)) + ": " + derivable.error.detail);
  } else {
    pass("synthetic pointer table is derivable from the track offsets");
  }

  auto diff = akao::verifyEncode(seq, wholeOverlay(seq, image), image);
  if (!diff.ok() || !diff.value.equal) {
    fail("synthetic verifyEncode reports equality",
         diff.ok() ? "differs at 0x" + hex(static_cast<std::uint32_t>(diff.value.offset), 4)
                   : diff.error.detail);
  } else {
    pass("synthetic verifyEncode reports equality");
  }

  // Determinism: encode twice, byte-identical (NFR-2).
  auto again = akao::encode(seq);
  if (!again.ok() || again.value != encoded.value) {
    fail("encode is deterministic", "second encode differs from the first");
  } else {
    pass("encode is deterministic");
  }
}

// THE NES IMPORT'S SHAPE: a model with NO byte image.
//
// This is the case `--export-psf` could not encode at all ("size field (0) implies a length of 16, but the
// sequence records 0"), and the case `akao::layoutImageLessSequence` exists for. It is tested as a ROUND
// TRIP through the same functions the export and its readers use, because the interesting failure is not
// whether the bytes are produced - the encoder's geometry gate already said that - but whether the bytes
// are a sequence `findSequences`/`decodeAt` ACCEPT, which is how every consumer locates it.
void testLayoutImageLessSequence() {
  say("\n[layout] an image-less model is laid out, encodes, and decodes again\n");
  TrackBytes t1{{0xA5, 0x04, 0x00, 0x16, 0xA0}};
  TrackBytes t2{{0xA1, 0x2A, 0xA3, 0x64, 0x53, 0xA0}};
  const std::vector<std::uint8_t> image = buildSequence(7, 3, kTimestamp, {t1, t2});
  auto decoded = akao::decode(image, 0x800110C0);
  if (!decoded.ok()) {
    fail("the layout fixture decodes", std::string(akseq::base::codeName(decoded.error.code)) + ": " +
                                          decoded.error.detail);
    return;
  }

  // STRIP THE BYTE IMAGE. This is exactly what "imported from a NES ROM" means: events with opcodes and
  // operands, and not one byte offset anywhere.
  akao::Sequence bare = decoded.value;
  bare.size = 0;
  bare.length = 0;
  bare.offset = 0;
  // AND THE TRACK MASK, which is the bug this test exists for: every consumer derives the track count
  // from the header's bitmask with `std::popcount`, so a model that never set it encodes a sequence that
  // DECLARES ZERO TRACKS and no reader can find - the bytes look perfect and `findSequences` skips them.
  // A fixture decoded from a real image already carries the mask, so it must be cleared here or this test
  // would sail over the bug exactly as the real export did.
  bare.trackBits = 0;
  for (auto& track : bare.tracks) {
    track.offset = 0;
    track.loopPoint = 0;
    track.loopEnd = 0;
    for (auto& event : track.events) event.offset = 0;
  }

  akao::layoutImageLessSequence(bare);
  if (bare.length == 0 ||
      static_cast<std::uint32_t>(bare.size) + 0x10u != bare.length) {
    fail("the layout sets size and length consistently", "length 0x" + std::to_string(bare.length));
    return;
  }
  pass("the layout gives the model an image (length 0x" + std::to_string(bare.length) + ")");

  auto encoded = akao::encode(bare, nullptr);
  if (!encoded.ok()) {
    fail("the laid-out model encodes", std::string(akseq::base::codeName(encoded.error.code)) + ": " +
                                          encoded.error.detail);
    return;
  }
  pass("the laid-out model encodes (" + std::to_string(encoded.value.size()) + " bytes)");

  auto again = akao::decode(encoded.value, 0x800110C0);
  if (!again.ok()) {
    fail("the encoded bytes DECODE BACK, which is how every consumer finds a sequence",
         std::string(akseq::base::codeName(again.error.code)) + ": " + again.error.detail);
    return;
  }
  if (again.value.tracks.size() != bare.tracks.size()) {
    fail("the round trip keeps every track",
         std::to_string(again.value.tracks.size()) + " != " + std::to_string(bare.tracks.size()));
    return;
  }
  pass("the encoded bytes decode back (" + std::to_string(again.value.tracks.size()) + " tracks, " +
       std::to_string(again.value.noteCount) + " notes)");

  // ---------------------------------------------------------------------------------------------
  // NOTHING MAY BE SWALLOWED BY THE INITIAL-STATE BLOCK
  // ---------------------------------------------------------------------------------------------
  //
  // The block this layout prepends is `FD TimeSignature` and `FE Measure` (2 operands each) and, since
  // the FF7-export detection fix, `E8 Tempo` (2 operands) - the trio the PSF players scan track 1's
  // first 128 bytes for. `FE Measure` was once written with ONE operand, so the encoder laid the
  // model's own first event one byte too early and the decoder read that event's opcode as the
  // measure's high operand. The track still looked plausible, every count the export printed was
  // unchanged (the MODEL still had the event), and the only observable was the BYTES. Measured on the
  // FF1 NES import: its `0xD0 LegatoOn` came back as `Measure measure 53249` = 0xD001, the measure's
  // `01` with the swallowed `D0` beside it.
  //
  // So the check is the OPCODE STREAM, not the note count: the decoded track must have the model's
  // event count and the same opcode at every index. A deliberately broken Measure (operandBytes 1)
  // fails this on the event count and on the third opcode, which is the falsification that makes it a
  // check rather than a formality.
  {
    const auto& wanted = bare.tracks[0].events;
    const auto& got = again.value.tracks[0].events;
    std::size_t firstDifference = 0;
    bool sameStream = wanted.size() == got.size();
    for (; sameStream && firstDifference < wanted.size(); ++firstDifference) {
      if (wanted[firstDifference].opcode != got[firstDifference].opcode) sameStream = false;
    }
    if (!sameStream) {
      fail("the first track survives the initial-state block",
           "the model has " + std::to_string(wanted.size()) + " event(s) and the round trip decoded " +
               std::to_string(got.size()) + "; first difference at event " +
               std::to_string(firstDifference));
    } else {
      pass("the first track survives the initial-state block, opcode for opcode (" +
           std::to_string(wanted.size()) + " events)");
    }

    // AND THE ROOT CAUSE ITSELF, IN THE BYTES. `dataStart` is 0x14 + 2 bytes per pointer, so with two
    // tracks the block starts at 0x18: FD 30 04 | FE 01 00 | E8 44 44 | <the model's first event>.
    // This model carries no tempo anywhere, so the E8 is the 80 BPM fallback both importers use; the
    // two operand bytes of the Measure are the ones that used to be missing, so both are asserted
    // directly - a future edit that widens or narrows 0xFE or 0xE8 fails here by address, not by
    // impression.
    const std::size_t block = 0x14 + 2 * bare.tracks.size();
    const std::size_t blockBytes = 3 + 3 + 3;  // FD 30 04, FE 01 00, E8 44 44
    const bool blockIsWideEnough = encoded.value.size() >= block + blockBytes + 1;
    if (!blockIsWideEnough || encoded.value[block] != 0xFD || encoded.value[block + 3] != 0xFE ||
        encoded.value[block + 4] != 0x01 || encoded.value[block + 5] != 0x00 ||
        encoded.value[block + 6] != 0xE8 || encoded.value[block + 7] != 0x44 ||
        encoded.value[block + 8] != 0x44 ||
        encoded.value[block + blockBytes] != wanted[3].opcode) {
      fail("the initial-state block writes its operands",
           blockIsWideEnough ? "bytes at the block are not FD 30 04 FE 01 00 E8 44 44 <first event>"
                             : "the encoded sequence is shorter than the block");
    } else {
      pass("the initial-state block writes every operand, so the first event keeps its byte");
    }
  }
}

// THE MODEL AN IMPORT HANDS THE EXPORT: events with opcodes and operands, and no byte image at all.
// This is what "converted from FF8/FF9/SNES/NES" means, and what `layoutImageLessSequence` exists for.
akao::Sequence withoutImage(akao::Sequence seq) {
  seq.size = 0;
  seq.length = 0;
  seq.offset = 0;
  seq.trackBits = 0;
  for (akao::Track& track : seq.tracks) {
    track.offset = 0;
    track.loopPoint = 0;
    track.loopEnd = 0;
    for (akao::Event& event : track.events) event.offset = 0;
  }
  return seq;
}

// THE PSF-SPU-PLAYER'S OWN EARLY-FORMAT DETECTION RULE, reduced to the bytes and run on the ORACLE's
// source (`source/src/providers/psf2_provider_audacious.cc`, `audacious_akao_initial_state_from_track`):
// track 1 begins at `0x16 + relative` where `relative` is the 16-bit pointer at 0x14; the first 128
// bytes of that track must hold an 0xE8 with a nonzero period, an 0xFD whose operands are a legal
// timebase/beat pair, and an 0xFE, with the three addresses inside one 64-byte window. A file that
// fails this reports `akaoDetected=0`/`driverType=0` and external players call it a corrupt stream.
//
// This is the check the FF7-export fix exists for, so it is asserted on the encoder's own bytes rather
// than through the external characterisation of the failure.
bool detectorFindsEarlyHeader(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 0x16) return false;
  const std::uint32_t relative =
      static_cast<std::uint32_t>(bytes[0x14]) | (static_cast<std::uint32_t>(bytes[0x15]) << 8);
  const std::uint32_t start = 0x16u + relative;
  if (start + 4u >= bytes.size()) return false;
  std::uint32_t limit = start + 128u;
  if (limit > bytes.size()) limit = static_cast<std::uint32_t>(bytes.size());
  std::uint32_t tempoAt = 0;
  std::uint32_t meterAt = 0;
  std::uint32_t measureAt = 0;
  for (std::uint32_t at = start; at < limit; ++at) {
    if (tempoAt == 0 && at + 2u < limit && bytes[at] == 0xE8) {
      const std::uint32_t value = static_cast<std::uint32_t>(bytes[at + 1u]) |
                                  (static_cast<std::uint32_t>(bytes[at + 2u]) << 8);
      if (value != 0) tempoAt = at;
    } else if (meterAt == 0 && at + 2u < limit && bytes[at] == 0xFD) {
      const unsigned timebase = bytes[at + 1u];
      const unsigned beats = bytes[at + 2u];
      if (timebase >= 12u && timebase <= 192u && 192u % timebase == 0u && beats >= 1u && beats <= 16u) {
        meterAt = at;
      }
    } else if (measureAt == 0 && at + 1u < limit && bytes[at] == 0xFE) {
      measureAt = at;
    }
  }
  if (tempoAt == 0 || meterAt == 0 || measureAt == 0) return false;
  const std::uint32_t last = std::max(tempoAt, std::max(meterAt, measureAt));
  const std::uint32_t first = std::min(tempoAt, std::min(meterAt, measureAt));
  return last - first <= 64u;
}

// THE INITIAL-STATE CLUSTER, WHICH IS THE DIFFERENCE BETWEEN A FILE THAT PLAYS AND ONE THAT DOES NOT.
//
// Lane-consolidated FF8/FF9 conversions move a source track's events - its tick-0 globals included -
// onto a lane track. The tempo therefore can land on a later track while the first output track gets
// only the default FD/FE block, and the players' detector scans TRACK 1'S FIRST 128 BYTES:
// measured on FF9 412/415/416 and FF8 303 they reported akaoDetected=0 driverType=0 before this fix,
// while the non-consolidated controls kept the trio on track 1 and reported detected=1.
//
// The check is made on the SERIALISED BYTES with the detector's own rule, so removing the
// normalisation fails here (the trio stays on track 2, track 1 has none) - not on a model property
// that the export never wrote.
void testInitialStateClusterNormalisation() {
  say("\n[initial state] the exported sequence must start track 1 with FD + FE + E8\n");

  // Track 1: ordinary setup events. Track 2: the tick-0 globals - exactly the lane-consolidation
  // shape. The operands are distinctive (`FD 30 04` is 48 ticks/beat in 4/4; `FE 05 00` is measure 5;
  // `E8 34 12` is period 0x1234) so a moved event is distinguishable from an injected default.
  TrackBytes t1{{0xA3, 0x64, 0xAA, 0x54, 0xA0}};
  TrackBytes t2{{0xFD, 0x30, 0x04, 0xFE, 0x05, 0x00, 0xE8, 0x34, 0x12, 0xA0}};
  const std::vector<std::uint8_t> image = buildSequence(1, 4, kTimestamp, {t1, t2});
  auto decoded = akao::decode(image, 0x800110C0);
  if (!decoded.ok()) {
    fail("the split-trio fixture decodes", std::string(akseq::base::codeName(decoded.error.code)) + ": " +
                                           decoded.error.detail);
    return;
  }
  akao::Sequence model = withoutImage(std::move(decoded.value));
  akao::layoutImageLessSequence(model);

  auto encoded = akao::encode(model);
  if (!encoded.ok()) {
    fail("the split-trio model lays out and encodes",
         std::string(akseq::base::codeName(encoded.error.code)) + ": " + encoded.error.detail);
    return;
  }
  pass("the split-trio model lays out and encodes (" + std::to_string(encoded.value.size()) + " bytes)");

  // THE BYTES THE DETECTOR SCANS, at the address it computes from the track pointer table.
  const std::size_t track1 = 0x14 + 2 * model.tracks.size();
  const bool prefixOk = encoded.value.size() >= track1 + 10 &&
                        encoded.value[track1 + 0] == 0xFD && encoded.value[track1 + 1] == 0x30 &&
                        encoded.value[track1 + 2] == 0x04 && encoded.value[track1 + 3] == 0xFE &&
                        encoded.value[track1 + 4] == 0x05 && encoded.value[track1 + 5] == 0x00 &&
                        encoded.value[track1 + 6] == 0xE8 && encoded.value[track1 + 7] == 0x34 &&
                        encoded.value[track1 + 8] == 0x12;
  if (!prefixOk) {
    fail("the tick-0 trio is moved from track 2 to the FRONT of track 1",
         "expected FD 30 04 FE 05 00 E8 34 12 at track 1's first byte");
  } else {
    pass("the tick-0 trio is moved from track 2 to the FRONT of track 1, operands intact");
  }
  if (!detectorFindsEarlyHeader(encoded.value)) {
    fail("the serialised sequence passes the PSF players' early-format detector",
         "the detector would report akaoDetected=0 for these bytes");
  } else {
    pass("the serialised sequence passes the PSF players' early-format detector");
  }

  // MOVED, NOT COPIED: track 2 still has its End but no longer carries the globals, so the song's
  // tempo/meter map has not gained a second tick-0 statement.
  auto roundTrip = akao::decode(encoded.value, 0x800110C0);
  if (!roundTrip.ok()) {
    fail("the normalised bytes decode again", roundTrip.error.detail);
    return;
  }
  const auto countGlobals = [](const akao::Track& track) {
    std::size_t count = 0;
    for (const akao::Event& event : track.events) {
      if (event.opcode == 0xFD || event.opcode == 0xFE || event.opcode == 0xE8) ++count;
    }
    return count;
  };
  if (roundTrip.value.tracks.size() < 2 || countGlobals(roundTrip.value.tracks[1]) != 0) {
    fail("the moved events leave their old track",
         "track 2 still carries " +
             std::to_string(roundTrip.value.tracks.size() < 2
                                ? std::size_t{99}
                                : countGlobals(roundTrip.value.tracks[1])) +
             " global event(s)");
  } else {
    pass("the moved events leave their old track (no duplicate tick-0 tempo/meter statement)");
  }

  // IDEMPOTENT: the normalised model is itself an already-good model, so a second layout may not
  // move or add anything. Byte-identical output is the assertion.
  akao::Sequence again = model;
  akao::layoutImageLessSequence(again);
  auto reencoded = akao::encode(again);
  if (!reencoded.ok() || reencoded.value != encoded.value) {
    fail("the normalisation is idempotent",
         reencoded.ok() ? "a second layout changed the exported bytes" : reencoded.error.detail);
  } else {
    pass("the normalisation is idempotent (second layout is byte-identical)");
  }

  // ---------------------------------------------------------------------------------------------
  // AN ALREADY-GOOD SEQUENCE MUST STAY BYTE-IDENTICAL
  // ---------------------------------------------------------------------------------------------
  //
  // The NES export is the measured real case: its three events already sit inside track 1's first 13
  // bytes (`FD 30 04 FE 01 00 ... E8` at +0x0D). Nothing may be injected in front of them - adding a
  // second FD/FE would be a silent change to a file that already reports detected=1.
  TrackBytes good{{0xFD, 0x30, 0x04, 0xFE, 0x01, 0x00, 0xE8, 0x34, 0x12, 0xA3, 0x64, 0xA0}};
  const std::vector<std::uint8_t> goodImage = buildSequence(2, 0, kTimestamp, {good});
  auto goodDecoded = akao::decode(goodImage, 0x800110C0);
  if (!goodDecoded.ok()) {
    fail("the already-good fixture decodes", goodDecoded.error.detail);
    return;
  }
  akao::Sequence goodModel = withoutImage(std::move(goodDecoded.value));
  akao::layoutImageLessSequence(goodModel);
  const auto goodNotes = goodModel.diagnostics.size();
  auto goodEncoded = akao::encode(goodModel);
  if (!goodEncoded.ok()) {
    fail("the already-good model encodes", goodEncoded.error.detail);
    return;
  }
  // The trio is at track 1's first byte and NOTHING was added: the first byte after it is still the
  // model's own `A3 Volume`.
  const std::size_t goodTrack1 = 0x14 + 2 * goodModel.tracks.size();
  const bool unchanged = goodEncoded.value.size() >= goodTrack1 + 12 &&
                         goodEncoded.value[goodTrack1 + 0] == 0xFD &&
                         goodEncoded.value[goodTrack1 + 3] == 0xFE &&
                         goodEncoded.value[goodTrack1 + 6] == 0xE8 &&
                         goodEncoded.value[goodTrack1 + 7] == 0x34 &&
                         goodEncoded.value[goodTrack1 + 8] == 0x12 &&
                         goodEncoded.value[goodTrack1 + 9] == 0xA3;
  if (!unchanged) {
    fail("an already-good sequence is left byte-identical",
         "expected FD 30 04 FE 01 00 E8 34 12 A3 at track 1's first byte");
  } else if (goodModel.diagnostics.size() != goodNotes) {
    fail("an already-good sequence is left byte-identical",
         "the layout still reported an initial-state normalisation");
  } else {
    pass("an already-good sequence is left byte-identical (nothing injected, nothing moved)");
  }
  if (!detectorFindsEarlyHeader(goodEncoded.value)) {
    fail("the already-good bytes pass the players' detector", "the detector rejected them");
  } else {
    pass("the already-good bytes pass the players' detector");
  }
}

void testGateCanFail() {
  say("\n[falsification] a changed model must change the bytes\n");
  // A corrupted event operand must move the output. This is the direct falsification of the gate:
  // if a mutation did not change the bytes, the comparison would prove nothing.
  TrackBytes t1{{0xA5, 0x04, 0x00, 0xA0}};
  const std::vector<std::uint8_t> image = buildSequence(9, 0, kTimestamp, {t1});

  auto decoded = akao::decode(image, 0);
  if (!decoded.ok()) {
    fail("falsification: source decodes", decoded.error.detail);
    return;
  }
  auto seq = decoded.value;
  if (seq.tracks.empty() || seq.tracks[0].events.size() < 3) {
    fail("falsification: source has the expected shape", "track or event layout is not as built");
    return;
  }
  seq.tracks[0].events[0].raw[0] = 0x05;  // Octave 4 -> 5, at sequence offset 0x17

  auto mutated = akao::verifyEncode(seq, wholeOverlay(seq, image), image);
  if (!mutated.ok()) {
    fail("falsification: mutated model still encodes", mutated.error.detail);
  } else if (mutated.value.equal) {
    fail("falsification: a mutated operand is detected",
         "the re-encoded bytes matched the original, so the comparison proves nothing");
  } else if (mutated.value.offset != 0x17 || mutated.value.expected != 0x04 ||
             mutated.value.actual != 0x05) {
    fail("falsification: first difference is located",
         "expected 0x17 (04 vs 05), got 0x" +
             hex(static_cast<std::uint32_t>(mutated.value.offset), 4));
  } else {
    pass("falsification: a mutated operand is detected at the right byte (0x17)");
  }

  auto seq2 = decoded.value;
  seq2.tracks[0].events[2].opcode = 0x01;  // the End at 0x19 -> a note instead
  auto mutated2 = akao::verifyEncode(seq2, wholeOverlay(seq2, image), image);
  if (mutated2.ok() && !mutated2.value.equal && mutated2.value.offset == 0x19) {
    pass("falsification: a mutated opcode is detected at the right byte (0x19)");
  } else {
    fail("falsification: a mutated opcode is detected at the right byte (0x19)",
         mutated2.ok() ? "offset 0x" + hex(static_cast<std::uint32_t>(mutated2.value.offset), 4)
                       : mutated2.error.detail);
  }
}

void expectFailure(const char* what, const akao::Result<std::vector<std::uint8_t>>& result,
                   Code code) {
  if (result.ok()) {
    fail(what, "accepted a sequence it should have rejected");
  } else if (result.error.code != code) {
    fail(what, std::string("wrong error: got ") + akseq::base::codeName(result.error.code) +
                   ", expected " + akseq::base::codeName(code));
  } else {
    pass(std::string(what) + " (" + akseq::base::codeName(result.error.code) + " at 0x" +
         hex(static_cast<std::uint32_t>(result.error.offset), 4) + ")");
  }
}

void testEncoderRejectsBadModels() {
  say("\n[rejection] malformed models must fail, not guess\n");
  TrackBytes t1{{0xA5, 0x04, 0x00, 0xA0}};  // Octave 4, note, End
  const std::vector<std::uint8_t> image = buildSequence(1, 0, kTimestamp, {t1});

  auto decoded = akao::decode(image, 0);
  if (!decoded.ok()) {
    fail("rejection cases: source decodes", decoded.error.detail);
    return;
  }
  const akao::Sequence& good = decoded.value;
  if (good.tracks.size() != 1 || good.tracks[0].events.size() != 3) {
    fail("rejection cases: source has the expected shape",
         "expected 1 track with 3 events, got " + std::to_string(good.tracks.size()) + " track(s)");
    return;
  }

  // A byte claimed by no event, appended after the End. `encode` must refuse rather than invent it,
  // and `measure` must name exactly that range so a caller can declare it. The padded frame and the
  // declared length are derived from one another so they cannot drift apart.
  std::vector<std::uint8_t> padded = image;
  padded.push_back(0xA8);
  akao::Sequence extended = good;
  extended.length = static_cast<std::uint32_t>(padded.size());
  extended.size = static_cast<std::uint16_t>(extended.length - 0x10);

  expectFailure("an uncovered byte is rejected by encode()", akao::encode(extended),
                Code::CorruptHeader);
  {
    auto ranges = akao::measure(extended);
    if (ranges.ok() && ranges.value.size() == 1 && ranges.value[0].end == padded.size() &&
        ranges.value[0].begin == padded.size() - 1) {
      pass("measure() names the uncovered byte as a one-byte range");
    } else {
      fail("measure() names the uncovered byte as a one-byte range",
           ranges.ok() ? std::to_string(ranges.value.size()) + " range(s)" : ranges.error.detail);
    }
  }

  // An overlay that would overwrite a byte the model already determines. This is the guard that
  // stops a decoding regression from being masked by the verbatim copy.
  {
    akao::SourceOverlay overlay;
    overlay.source = padded;
    overlay.sourceOffset = 0;
    overlay.ranges.push_back({akao::kTrackPointerTable, akao::kTrackPointerTable + 1});
    expectFailure("an overlay overlapping a decoded byte is rejected",
                  akao::encodePreservingSource(extended, overlay), Code::CorruptHeader);
  }

  // An overlay that leaves the hole unfilled is still an error: preservation must be complete.
  {
    akao::SourceOverlay overlay;
    overlay.source = padded;
    overlay.sourceOffset = 0;  // no ranges at all
    expectFailure("an overlay missing an uncovered byte is rejected",
                  akao::encodePreservingSource(extended, overlay), Code::CorruptHeader);
  }

  // An overlay pointing at a frame too short to hold the sequence.
  {
    akao::SourceOverlay overlay;
    overlay.source = std::span<const std::uint8_t>(image.data(), 8);
    overlay.sourceOffset = 0;
    expectFailure("an overlay with a short source frame is rejected",
                  akao::encodePreservingSource(extended, overlay), Code::TrackOutOfRange);
  }

  // An overlay whose ranges are not ascending/disjoint.
  {
    akao::SourceOverlay overlay;
    overlay.source = padded;
    overlay.sourceOffset = 0;
    overlay.ranges.push_back({static_cast<std::uint32_t>(padded.size()) - 1,
                              static_cast<std::uint32_t>(padded.size())});
    overlay.ranges.push_back({akao::kTrackPointerTable, akao::kTrackPointerTable + 1});
    expectFailure("an overlay with descending ranges is rejected",
                  akao::encodePreservingSource(extended, overlay), Code::CorruptHeader);
  }

  // Track 2's data starts after track 1's, so pointing a copied event back at track 1's first byte
  // collides with the Octave event, which writes 0xA5 there.
  {
    akao::Sequence overlapped = good;
    akao::Event duplicate = overlapped.tracks[0].events[0];
    duplicate.offset =
        static_cast<std::uint32_t>(image.size()) - 4;  // the End opcode position: already claimed
    duplicate.opcode = 0xA1;              // and a different byte value
    duplicate.operandBytes = 1;
    duplicate.raw[0] = 0x99;
    overlapped.tracks[0].events.push_back(duplicate);
    expectFailure("overlapping events with different bytes are rejected", akao::encode(overlapped),
                  Code::CorruptHeader);
  }

  // ambiguous rather than rejected, because the model still determines every byte.
  {
    akao::Sequence shared = good;
    akao::Event duplicate = shared.tracks[0].events[0];  // same offset, same bytes
    shared.tracks[0].events.push_back(duplicate);
    akao::EncodeReport report{};
    auto encoded = akao::encode(shared, &report);
    if (encoded.ok() && report.ambiguousBytes == 2) {
      pass("two events agreeing on the same bytes are reported, not rejected (2 ambiguous bytes)");
    } else {
      fail("two events agreeing on the same bytes are reported, not rejected",
           encoded.ok() ? "ambiguousBytes = " + std::to_string(report.ambiguousBytes)
                        : encoded.error.detail);
    }
  }

  // An event whose operand count exceeds what `raw` can reproduce.
  {
    akao::Sequence wide = good;
    wide.tracks[0].events[0].operandBytes = 4;
    auto wideResult = akao::encode(wide);
    expectFailure("an event with more operand bytes than `raw` holds is rejected",
                  wideResult, Code::CorruptHeader);
  }

  // size/length disagreement.
  {
    akao::Sequence lying = good;
    lying.length += 4;
    expectFailure("size/length disagreement is rejected", akao::encode(lying), Code::CorruptHeader);
  }

  // A track offset inside the pointer table.
  {
    akao::Sequence inside = good;
    inside.tracks[0].offset = akao::kTrackPointerTable;
    expectFailure("a track starting inside the pointer table is rejected", akao::encode(inside),
                  Code::CorruptHeader);
  }

  // An event offset past the sequence.
  {
    akao::Sequence outOfRange = good;
    outOfRange.tracks[0].events[0].offset = outOfRange.length;
    expectFailure("an event past the sequence end is rejected", akao::encode(outOfRange),
                  Code::CorruptHeader);
  }

  // verifyEncode on a source span that cannot hold the sequence.
  {
    auto shortSpan = akao::verifyEncode(good, wholeOverlay(good, image),
                                        std::span<const std::uint8_t>(image.data(), 4));
    if (shortSpan.ok()) {
      fail("verifyEncode rejects a too-short source span", "it accepted one");
    } else {
      pass(std::string("verifyEncode rejects a too-short source span (") +
           akseq::base::codeName(shortSpan.error.code) + ")");
    }
  }
}

// ---------------------------------------------------------------------------
// THE COLLAPSING DELTA STREAM: consecutive Volume events must keep their ticks
//
// AKAO's clock is advanced ONLY by the note/tie/rest byte families (akao_seq.cpp: `tick += delta`
// lives in the `op <= 0x99` branch and nowhere else). A control event carries an operand and NO
// time. So a model whose events sit at ticks 36, 38, 40, 43, 45 - which is exactly the FF3 volume
// decay - used to encode as five `A3` bytes in a row, and `psfinfo --disasm` read all five at tick
// 36. Measured before the fix, on FF3 song 42's export:
//
//     +0x2E op A3 Volume tick 36 value 104
//     +0x30 op A3 Volume tick 36 value 104
//     +0x32 op A3 Volume tick 36 value 97
//
// and after it:
//
//     +0x2E op A3 Volume tick 36 value 104
//     +0x30 op 95 Rest   tick 36 d 3
//     +0x31 op A3 Volume tick 39 value 104
//     +0x33 op 95 Rest   tick 39 d 3
//     +0x34 op A3 Volume tick 42 value 97
//
// THE OBSERVABLE IS THE TICK OF EACH `A3`, so this walks the emitted bytes with the format's own
// rules - the same arithmetic `akao_seq.cpp` uses, written out here so the check does not depend on
// the decoder's sequence LOCATOR picking this sequence out of the frame. The walk is deliberately
// linear, which is all a frame with no branches needs.
void testConsecutiveControlsKeepTheirTicks() {
  say("\n[timing] consecutive control events each carry their own wait\n");
  const bool verbose = akseq::base::debugEnvSet("AKSEQ_TEST_TIMING_DEBUG");

  // The operand count per opcode, 0xA0..0xFF. Only the opcodes this test can emit matter, and the
  // defaults are the format's own widths (docs/02 2.16).
  const auto operandCount = [](std::uint8_t op) -> int {
    switch (op) {
      case 0xA0: case 0xA6: case 0xA7: case 0xC2: case 0xC3: case 0xC4: case 0xC5: case 0xC8:
      case 0xCA: case 0xCC: case 0xCD: case 0xED:
        return 0;
      case 0xE8: case 0xFD: case 0xFE: case 0xEE:
        return 2;
      default:
        return 1;
    }
  };

  // Walk the emitted bytes and return the tick of every `0xA3` in stream order. Returns an empty
  // vector and a reason when the bytes are not walkable at all.
  const auto volumeTicks = [&](const std::vector<std::uint8_t>& image,
                               std::vector<std::int32_t>* ticks) -> std::string {
    if (image.size() < 0x18) return "the image is shorter than a header and one pointer";
    const std::uint32_t trackOffset = 0x14 + 2 + (image[0x14] | (image[0x15] << 8));
    const std::uint32_t length = 0x10 + (image[6] | (image[7] << 8));
    if (length > image.size()) return "the declared length runs past the image";
    static constexpr std::int32_t kDelta[11] = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};
    std::int32_t tick = 0;
    std::uint32_t at = trackOffset;
    std::size_t guard = 0;
    while (at < length && ++guard < 4096) {
      const std::uint8_t op = image[at];
      if (akseq::base::debugEnvSet("AKSEQ_TEST_TIMING_DEBUG")) {
        std::printf("      walk-state at=0x%X image[0x16..0x20]=%02X %02X %02X %02X %02X %02X "
                    "%02X %02X %02X %02X %02X\n",
                    at, image[0x16], image[0x17], image[0x18], image[0x19], image[0x1A], image[0x1B],
                    image[0x1C], image[0x1D], image[0x1E], image[0x1F], image[0x20]);
      }
      if (op <= 0x99) {
        tick += kDelta[op % 11];
        ++at;
        continue;
      }
      if (op == 0xA0) break;
      if (op < 0xA0) return "a byte in the undefined range reached the walk";
      if (op == 0xA3) ticks->push_back(tick);
      if (akseq::base::debugEnvSet("AKSEQ_TEST_TIMING_DEBUG")) {
        std::printf("      walk at=0x%X op=%02X tick=%d operands=%d\n", at, op, tick,
                    operandCount(op));
      }
      const int operands = operandCount(op);
      if (at + 1 + static_cast<std::uint32_t>(operands) > length) {
        return "an event's operands run past the sequence end";
      }
      at += 1 + static_cast<std::uint32_t>(operands);
    }
    return std::string();
  };

  const auto build = []() {
    // A bare imported model: four `0xA3 Volume` controls and End, NO note and no rest. That is the
    // model shape this defect is about - controls with no note to attach their time to - and it also
    // isolates the ENCODER: with nothing but controls, the only time in the stream is the filler the
    // encoder lays down, so a tick that survives proves the filler wrote it.
    const TrackBytes track{{0xA3, 0x28, 0xA3, 0x1E, 0xA3, 0x14, 0xA3, 0x0A, 0xA0}};
    const std::vector<std::uint8_t> image = buildSequence(31, 0, kTimestamp, {track});
    akao::Sequence seq;
    auto decoded = akao::decode(image, 0);
    if (decoded.ok()) {
      seq = decoded.value;
    } else {
      seq.tracks.resize(1);
    }
    // Strip the byte image: this is what an imported model is (no offsets, no length).
    seq.size = 0;
    seq.length = 0;
    seq.offset = 0;
    for (auto& t : seq.tracks) {
      t.offset = 0;
      t.loopPoint = 0;
      t.loopEnd = 0;
      for (auto& e : t.events) e.offset = 0;
    }
    return seq;
  };

  // Move the four volume controls onto the per-frame ticks the format cannot write (26, 28, 31, 33),
  // each inside the rest's window, and return the first state's controls in order.
  const auto modelWithVolumes = [&](const std::vector<std::int32_t>& ticks,
                                    const std::vector<std::uint8_t>& values) {
    akao::Sequence seq = build();
    std::size_t next = 0;
    for (akao::Event& e : seq.tracks[0].events) {
      if (e.opcode == 0xA3 && next < ticks.size()) {
        e.tick = ticks[next];
        e.operand = values[next];
        e.raw[0] = values[next];
        e.operandBytes = 1;
        ++next;
      }
    }
    return seq;
  };

  const auto emittedTicks = [&](const akao::Sequence& model,
                                std::vector<std::int32_t>* ticks) -> std::string {
    akao::Sequence laidOut = model;
    akao::layoutImageLessSequence(laidOut);
    if (verbose) {
      std::printf("    laid-out model:");
      for (const akao::Event& e : laidOut.tracks[0].events) {
        std::printf(" [%02X tick=%d d=%d]", e.opcode, e.tick, e.deltaTime);
      }
      std::printf("\n");
    }
    auto encoded = akao::encode(laidOut);
    if (!encoded.ok()) return std::string("encode: ") + encoded.error.detail;
    if (verbose) {
      std::printf("    bytes 0x14..:");
      for (std::size_t i = 0x14; i < encoded.value.size(); ++i) {
        std::printf(" %02X", encoded.value[i]);
      }
      std::printf("\n");
    }
    const std::string why = volumeTicks(encoded.value, ticks);
    if (verbose) {
      std::printf("    Volume ticks:");
      for (std::int32_t t : *ticks) std::printf(" %d", t);
      std::printf("\n");
    }
    return why;
  };

  // THE FAILING CASE. Four controls 2 ticks apart inside the 36-tick window between the rest and the
  // note - the FF3 decay's shape, and a run the delta table cannot write at 2-tick spacing. The
  // window has room for three steps at the 3-tick minimum, so one is made coarser; what must survive
  // is that the rest land on SEPARATE increasing ticks rather than collapsing onto one.
  {
    const std::vector<std::int32_t> wanted{36, 38, 40, 42};
    const std::vector<std::uint8_t> values{40, 30, 20, 10};
    std::vector<std::int32_t> ticks;
    const std::string why = emittedTicks(modelWithVolumes(wanted, values), &ticks);
    if (!why.empty()) {
      fail("consecutive Volume events are emitted", why);
    } else if (ticks.empty()) {
      fail("consecutive Volume events are emitted", "no Volume event survived the re-grid");
    } else {
      bool strictlyIncreasing = true;
      for (std::size_t i = 1; i < ticks.size(); ++i) {
        if (ticks[i] <= ticks[i - 1]) strictlyIncreasing = false;
      }
      if (!strictlyIncreasing) {
        std::string all;
        for (std::int32_t t : ticks) all += " " + std::to_string(t);
        fail("consecutive Volume events land on their own ticks",
             "the ticks collapsed onto one another:" + all);
      } else {
        std::string all;
        for (std::int32_t t : ticks) all += " " + std::to_string(t);
        pass("consecutive Volume events land on their own ticks (" + all + ")");
      }
    }
  }

  // THE CONTROL: the model already gives these writable, strictly increasing ticks (40, 46, 52, 58),
  // so the encoder must carry them through without re-spacing or duplicating anything - the property
  // the G2 gate asserts for a model the import already spaced. The tick VALUES can sit a few ticks
  // later than the model's own because the layout lays a state block in front of the track, which is a
  // pure translation; what must be identical is the GAPS.
  {
    const std::vector<std::int32_t> wanted{40, 46, 52, 58};
    const std::vector<std::uint8_t> values{40, 30, 20, 10};
    std::vector<std::int32_t> ticks;
    const std::string why = emittedTicks(modelWithVolumes(wanted, values), &ticks);
    bool exactGaps = why.empty() && ticks.size() == wanted.size();
    for (std::size_t i = 1; exactGaps && i < wanted.size(); ++i) {
      if (ticks[i] - ticks[i - 1] != wanted[i] - wanted[i - 1]) exactGaps = false;
    }
    if (exactGaps) {
      std::string all;
      for (std::int32_t t : ticks) all += " " + std::to_string(t);
      pass("writable gaps are carried unchanged, not re-spaced (" + all + ")");
    } else {
      std::string all;
      for (std::int32_t t : ticks) all += " " + std::to_string(t);
      fail("writable gaps are carried unchanged, not re-spaced",
           why.empty() ? "ticks came back as:" + all : why);
    }
  }
}

void testDecoderRejectsItsOwnGarbage() {
  say("\n[decoder] undefined and unknown bytes must still be refused\n");
  // The decoder must still refuse 0x9A-0x9F and 0xE0-0xE7, which is what lets the opcode table's
  // operand widths be trusted.
  constexpr std::array<std::uint8_t, 3> kRejected{0x9A, 0xE0, 0xFF};
  for (const std::uint8_t op : kRejected) {
    TrackBytes t{{0xA5, 0x04, op, 0xA0}};
    const std::vector<std::uint8_t> image = buildSequence(2, 0, kTimestamp, {t});
    auto decoded = akao::decode(image, 0);
    if (decoded.ok()) {
      fail("decoder rejects byte 0x" + hex(op, 2), "it decoded a track containing it");
    } else {
      pass("decoder rejects byte 0x" + hex(op, 2) + " (" +
           akseq::base::codeName(decoded.error.code) + ")");
    }
  }
}

// ---------------------------------------------------------------------------
// A NOTE'S OWN CONTROL, AND TWO ATTACKS THE DELTA TABLE CANNOT REACH
//
// The hub gives a note its level/envelope control ON THE NOTE'S OWN TICK, and a drum or shaker track can
// carry two attacks 1 or 2 ticks apart. Neither is encodable once the note is already in the stream (a
// note byte IS its span, and the delta table's smallest wait is 3), and `insertTimingFiller` answered
// that by returning false - which made the caller write the WHOLE TRACK with no time bytes, so its clock
// advanced only by the notes' own spans.
//
// MEASURED before the fix, on Mario 64 "02 Title Theme" through the FF7 driver (2026-11-17 N64 audit):
// track 17 of 23 read back with 1452 notes packed into 6054 ticks instead of 14594, track 21 with 874
// into 3496 instead of 14548 - a 2.4x and 4.2x rush. The user's words: "track 1 was all over the place".
//
// The fix moves the note-start control to the note's third tick, cuts an overlapping gate at the next
// attack, and drops an attack whose step is 1 or 2 ticks (no arrangement of bytes can place it). What
// this checks is the property the ear hears first: THE TRACK'S CLOCK STILL REACHES THE MODEL'S END.
// Without the fix the track reports "WARNING: an image-less track's timing could not be encoded" and
// decodes to a fraction of its length, so both checks below fail.
// ---------------------------------------------------------------------------
void testOverlappingAttacksKeepTheTrackClock() {
  say("\n[layout] a note's own control and 1-2 tick attacks keep the track's clock\n");

  akao::Sequence model;
  model.tracks.resize(1);
  akao::Track& track = model.tracks[0];

  const auto addNote = [&track](std::int32_t tick, int key) {
    akao::Event e;
    e.category = akao::Category::Note;
    e.mnemonic = "Note";
    e.tick = tick;
    e.key = key;
    // The byte's own length code: `opcode % 11` indexes the delta table, so index 10 is 4 ticks.
    e.opcode = static_cast<std::uint8_t>((key % 12) * 11 + 10);
    e.deltaTime = 4;
    e.duration = 4;
    track.events.push_back(e);
    // THE HUB'S SHAPE: the note's level control lands on the note's own tick, AFTER the note.
    akao::Event ctl;
    ctl.category = akao::Category::Control;
    ctl.mnemonic = "Volume";
    ctl.opcode = 0xA3;
    ctl.operandBytes = 1;
    ctl.raw[0] = 100;
    ctl.operand = 100;
    ctl.tick = tick;
    track.events.push_back(ctl);
  };

  for (std::int32_t tick : {0, 6, 12, 18, 24}) addNote(tick, 60);
  // 1- and 2-tick steps with a 4-tick gate: every one of these overlaps the note before it.
  for (std::int32_t tick : {26, 27, 29, 30, 32, 33}) addNote(tick, 62);
  for (std::int32_t tick : {100, 106, 112}) addNote(tick, 64);
  addNote(200, 67);

  akao::layoutImageLessSequence(model);

  bool warned = false;
  for (const std::string& line : model.diagnostics) {
    if (line.rfind("WARNING:", 0) == 0) warned = true;
  }
  if (warned) {
    fail("the track's own timing is encodable", "the layout still reports a track it cannot time");
  } else {
    pass("the track's own timing is encodable (no untimed track)");
  }

  auto encoded = akao::encode(model, nullptr);
  if (!encoded.ok()) {
    fail("the model with 1- and 2-tick attacks encodes",
         std::string(akseq::base::codeName(encoded.error.code)) + ": " + encoded.error.detail);
    return;
  }
  auto again = akao::decode(encoded.value, 0x800110C0);
  if (!again.ok()) {
    fail("the encoded bytes decode back",
         std::string(akseq::base::codeName(again.error.code)) + ": " + again.error.detail);
    return;
  }
  std::int32_t lastTick = 0;
  for (const akao::Event& e : again.value.tracks.at(0).events) {
    if (e.category != akao::Category::End) lastTick = std::max(lastTick, e.tick);
  }
  if (lastTick < 199) {
    fail("the decoded clock reaches the model's last attack (tick 200)",
         "the last event decoded at tick " + std::to_string(lastTick));
  } else {
    pass("the decoded clock reaches the model's last attack (tick " + std::to_string(lastTick) + ")");
  }
}

// ---------------------------------------------------------------------------
// The gate itself: every .minipsf fixture, byte-for-byte.
// ---------------------------------------------------------------------------

std::vector<fs::path> collectMiniPsf(const fs::path& dir) {
  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    if (lowered(entry.path().extension().string()) == ".minipsf") files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

struct SongResult {
  std::string name;
  std::size_t tracks = 0;
  std::size_t events = 0;
  std::size_t bytes = 0;
  std::size_t eventBytes = 0;
  std::size_t preserved = 0;
  std::size_t runs = 0;
  int coverage = 100;
};

// ---------------------------------------------------------------------------
// Note length: the driver's cut, and the two switches that suppress it
//
// AKAO's default is to CUT a note shortly before the next one starts. The encoder side of that is the
// constant 2 subtracted from an encoded duration, and it is suppressed when either Slur (0xCC/0xCD) or
// Legato (0xD0/0xD1) is on. The user's own description of the driver - "the akao driver also cuts
// notes before the next note plays", with legato "a trigger switch that turns legato on and off" - is
// what this checks against the bytes.
//
// This had NO TEST at all until now, on an item that was on the user's list of what was wrong.
//
// The note byte 0x0A has duration index 10, so kDeltaTimeTable[10] = 4. With the cut it sounds for 2
// ticks; with legato or slur, 4.
// ---------------------------------------------------------------------------
void testNoteLength() {
  std::printf("\nnote length: the cut, legato and slur\n");

  struct Case {
    const char* what;
    std::vector<std::uint8_t> track;
    std::uint16_t expectedFirst;
    std::uint16_t expectedSecond;  // 0 when the case has only one note
  };

  // 0x0A is a note (below the tie threshold 0x83 and the rest threshold 0x8F): pitch class 0,
  // duration index 10, so deltaTime 4.
  const Case cases[] = {
      {"a plain note is cut two ticks short", {0x0A, 0xA0}, 2, 0},
      {"LegatoOn suppresses the cut", {0xD0, 0x0A, 0xA0}, 4, 0},
      {"SlurOn suppresses the cut too", {0xCC, 0x0A, 0xA0}, 4, 0},
      // The one that proves it is a STATE and not a per-note flag: the first note is long, the second
      // is short again, from the same two bytes in the same track.
      {"LegatoOff restores the cut", {0xD0, 0x0A, 0xD1, 0x0A, 0xA0}, 4, 2},
      {"SlurOff restores the cut", {0xCC, 0x0A, 0xCD, 0x0A, 0xA0}, 4, 2},
  };

  for (const Case& c : cases) {
    const TrackBytes t1{c.track};
    const std::vector<std::uint8_t> image = buildSequence(11, 0, kTimestamp, {t1});
    auto decoded = akao::decode(image, 0);
    if (!decoded.ok()) {
      fail(c.what, std::string("decode failed: ") + decoded.error.detail);
      continue;
    }
    const akao::Sequence& seq = decoded.value;
    if (seq.tracks.size() != 1) {
      fail(c.what, "expected one track");
      continue;
    }
    // Notes only: the control opcodes are events too and have no duration of their own.
    std::vector<const akao::Event*> notes;
    for (const akao::Event& e : seq.tracks[0].events) {
      if (e.category == akao::Category::Note) notes.push_back(&e);
    }
    if (notes.size() != (c.expectedSecond == 0 ? 1u : 2u)) {
      fail(c.what, "expected " + std::to_string(c.expectedSecond == 0 ? 1 : 2) + " note(s), got " +
                       std::to_string(notes.size()));
      continue;
    }
    if (notes[0]->duration != c.expectedFirst) {
      fail(c.what, "first note sounds for " + std::to_string(notes[0]->duration) +
                       " tick(s), expected " + std::to_string(c.expectedFirst));
      continue;
    }
    if (c.expectedSecond != 0 && notes.size() > 1 && notes[1]->duration != c.expectedSecond) {
      fail(c.what, "second note sounds for " + std::to_string(notes[1]->duration) +
                       " tick(s), expected " + std::to_string(c.expectedSecond));
      continue;
    }
    pass(c.what);
  }
}

void testFixtures() {
  const fs::path dir(g_fixtureDir);
  if (!fs::is_directory(dir)) {
    std::printf("SKIP: fixture directory does not exist: %s\n", dir.string().c_str());
    std::printf("      Fixtures are user-supplied and never committed (dossier D9).\n");
    std::printf("      Point the build at them with -DAKSEQ_FIXTURE_DIR=<dir>.\n");
    std::printf("      A skipped gate is not a passing gate.\n");
    std::fflush(stdout);
    std::exit(3);
  }

  const auto files = collectMiniPsf(dir);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    std::printf("      A skipped gate is not a passing gate.\n");
    std::fflush(stdout);
    std::exit(3);
  }

  std::printf("\ngate G2 (AKAO codec round-trip) over %zu file(s) in %s\n\n", files.size(),
              dir.string().c_str());
  std::fflush(stdout);

  std::size_t songsPassed = 0;
  std::size_t songsFailed = 0;
  std::vector<SongResult> results;
  results.reserve(files.size());

  for (const auto& file : files) {
    const std::string name = file.filename().string();
    // Print before the work, not after: if a song crashes the gate, this is the last line seen.
    std::printf("%-46s ", name.c_str());
    std::fflush(stdout);

    auto chain = akseq::psf::loadChain(file);
    if (!chain.ok()) {
      std::printf("\n");
      fail(name, std::string("chain: ") + akseq::base::codeName(chain.error.code) + ": " +
                     chain.error.detail);
      ++songsFailed;
      continue;
    }
    auto program = akseq::psf::flatten(chain.value);
    if (!program.ok()) {
      std::printf("\n");
      fail(name, std::string("flatten: ") + akseq::base::codeName(program.error.code) + ": " +
                     program.error.detail);
      ++songsFailed;
      continue;
    }
    const std::span<const std::uint8_t> image(program.value.image);

    auto decoded = akao::decode(image, program.value.loadVma);
    if (!decoded.ok()) {
      std::printf("\n");
      fail(name, std::string("decode: ") + akseq::base::codeName(decoded.error.code) + ": " +
                     decoded.error.detail);
      ++songsFailed;
      continue;
    }
    const akao::Sequence& seq = decoded.value;
    if (static_cast<std::size_t>(seq.offset) + seq.length > image.size()) {
      std::printf("\n");
      fail(name, "the decoded sequence lies outside the flattened image");
      ++songsFailed;
      continue;
    }

    auto derivable = akao::checkDerivable(seq);
    if (!derivable.ok()) {
      std::printf("\n");
      fail(name, std::string("checkDerivable: ") + akseq::base::codeName(derivable.error.code) +
                     ": " + derivable.error.detail);
      ++songsFailed;
      continue;
    }

    // The overlay is exactly the bytes no event claims, computed from the model alone.
    auto ranges = akao::measure(seq);
    if (!ranges.ok()) {
      std::printf("\n");
      fail(name, std::string("measure: ") + akseq::base::codeName(ranges.error.code) + ": " +
                     ranges.error.detail);
      ++songsFailed;
      continue;
    }
    akao::SourceOverlay overlay;
    overlay.source = image;
    overlay.sourceOffset = seq.offset;
    overlay.ranges = ranges.value;

    akao::EncodeReport report{};
    auto encoded = akao::encodePreservingSource(seq, overlay, &report);
    if (!encoded.ok()) {
      std::printf("\n");
      fail(name, std::string("encode: ") + akseq::base::codeName(encoded.error.code) + ": " +
                     encoded.error.detail);
      ++songsFailed;
      continue;
    }
    if (encoded.value.size() != seq.length) {
      std::printf("\n");
      fail(name, "encoded " + std::to_string(encoded.value.size()) + " bytes, expected " +
                     std::to_string(seq.length));
      ++songsFailed;
      continue;
    }

    const std::uint8_t* source = image.data() + seq.offset;
    std::size_t firstDiff = encoded.value.size();
    for (std::size_t i = 0; i < encoded.value.size(); ++i) {
      if (encoded.value[i] != source[i]) {
        firstDiff = i;
        break;
      }
    }
    if (firstDiff != encoded.value.size()) {
      std::printf("\n");
      char detail[224];
      std::snprintf(detail, sizeof(detail),
                    "first differing byte at sequence offset 0x%zX (image offset 0x%X): "
                    "original 0x%02X, re-encoded 0x%02X  [%zu bytes compared]",
                    firstDiff, seq.offset + static_cast<std::uint32_t>(firstDiff), source[firstDiff],
                    encoded.value[firstDiff], encoded.value.size());
      fail(name, detail);
      ++songsFailed;
      continue;
    }

    SongResult result;
    result.name = name;
    result.tracks = seq.tracks.size();
    result.events = report.events;
    result.bytes = encoded.value.size();
    result.eventBytes = report.eventBytes;
    result.preserved = report.preservedBytes;
    result.runs = ranges.value.size();
    result.coverage = report.eventCoveragePercent();
    results.push_back(result);
    ++songsPassed;

    std::printf("ok  tracks %2zu  events %5zu  bytes %6zu  model %6zu  preserved %5zu  %3d%%\n",
                result.tracks, result.events, result.bytes, result.eventBytes, result.preserved,
                result.coverage);
    std::fflush(stdout);
  }

  std::size_t totBytes = 0, totEvent = 0, totPreserved = 0, totEvents = 0, totTracks = 0;
  for (const SongResult& r : results) {
    totBytes += r.bytes;
    totEvent += r.eventBytes;
    totPreserved += r.preserved;
    totEvents += r.events;
    totTracks += r.tracks;
  }
  const int coverage = totBytes == 0 ? 0 : static_cast<int>((100 * totEvent) / totBytes);

  // The songs that need the most preserved bytes, so the gap is attributable per song.
  std::vector<const SongResult*> worst;
  for (const SongResult& r : results) worst.push_back(&r);
  std::sort(worst.begin(), worst.end(),
            [](const SongResult* a, const SongResult* b) { return a->preserved > b->preserved; });
  std::printf("\nlargest unclaimed regions (model gap, not encoder work):\n");
  for (std::size_t i = 0; i < worst.size() && i < 8; ++i) {
    std::printf("  %-46s preserved %5zu of %6zu bytes  (%zu range(s), model %d%%)\n",
                worst[i]->name.c_str(), worst[i]->preserved, worst[i]->bytes, worst[i]->runs,
                worst[i]->coverage);
  }
  std::fflush(stdout);

  std::printf("\n----------------------------------------\n");
  std::printf("songs            : %zu byte-exact, %zu failed\n", songsPassed, songsFailed);
  std::printf("tracks           : %zu\n", totTracks);
  std::printf("events           : %zu\n", totEvents);
  std::printf("bytes            : %zu re-encoded and compared byte for byte\n", totBytes);
  std::printf("  from the model : %zu (%.1f%%)\n", totEvent,
              totBytes == 0 ? 0.0
                            : 100.0 * static_cast<double>(totEvent) / static_cast<double>(totBytes));
  std::printf("  preserved      : %zu (%.1f%%) -- code the single-path walk does not reach;\n"
              "                   closing this is decoder work (follow every control-flow\n"
              "                   transfer), not encoder work. See this file's header.\n",
              totPreserved,
              totBytes == 0
                  ? 0.0
                  : 100.0 * static_cast<double>(totPreserved) / static_cast<double>(totBytes));
  std::fflush(stdout);

  if (songsPassed != 0 && coverage < kModelCoverageFloorPercent) {
    fail("model coverage floor",
         "model determines " + std::to_string(coverage) + "% of the bytes, below the floor of " +
             std::to_string(kModelCoverageFloorPercent) +
             "% (measured at 77.2% when this gate was written): the walk has stopped reaching a "
             "region it used to reach");
  } else if (songsPassed != 0) {
    pass("model coverage " + std::to_string(coverage) + "% is at or above the floor of " +
         std::to_string(kModelCoverageFloorPercent) +
         "% (measured 77.2% at gate introduction)");
  }

  if (songsFailed == 0) {
    std::printf("G2 CODEC ROUND-TRIP GREEN: %zu/%zu songs byte-exact, %d%% of bytes from the "
                "model\n", songsPassed, files.size(), coverage);
  } else {
    std::printf("\nG2 RED: %zu song(s) are not byte-exact. This is a finding, not a licence to\n"
                "weaken the assertion (docs/04 4.11).\n",
                songsFailed);
  }
  std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
  // Unbuffered stdout before anything else: if this gate dies, its log must survive. Line buffering
  // (`_IOLBF`) is *not* usable here — the MSVC CRT routes a line-buffered stdout through a code
  // path that fail-fasts on a redirected handle, which is exactly how CTest runs it, so the gate
  // would crash before printing a single line. `_IONBF` is the safe choice.
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  if (argc > 1) g_fixtureDir = argv[1];

  std::printf("G2 setup: fixture-independent checks (the gate must be able to fail)\n");
  std::fflush(stdout);
  testSyntheticRoundTrip();
  testLayoutImageLessSequence();
  testInitialStateClusterNormalisation();
  testGateCanFail();
  testEncoderRejectsBadModels();
  testDecoderRejectsItsOwnGarbage();
  testConsecutiveControlsKeepTheirTicks();
  testOverlappingAttacksKeepTheTrackClock();
  // Before testFixtures(), which exits 3 when the fixtures are absent. A check placed after it would
  // never run on a machine without them, and a skipped gate is not a passing gate.
  testNoteLength();
  std::printf("fixture-free checks: %d passed, %d failed\n", g_pass, g_fail);
  std::fflush(stdout);

  testFixtures();  // exits 3 when the fixtures are absent

  std::printf("\n========================================\n");
  std::printf("checks: %d passed, %d failed\n", g_pass, g_fail);
  std::fflush(stdout);
  return g_fail == 0 ? 0 : 1;
}
