// Akao Sequencer — the MML view, round-tripped.
//
// WHAT THIS FILE IS. `codec::akao::Sequence` is the one model; `akseq/mml` renders it as BRR890's PS1
// early AKAO MML and reads that text back. The claim under test is the user's own framing —
// "everything that imported MML will update sequencer tab data, and vice versa" — which is only true
// if the text is a faithful view, so the assertion is the strongest one available:
//
//     sequence -> toMml -> fromMml -> sequence'   must satisfy   sequence' == sequence
//
// compared EVENT BY EVENT (opcode, all three operand bytes, tick, delta, duration, key, branch
// target) and then ALSO BYTE BY BYTE, by re-encoding the reparsed model with the unclaimed-byte
// overlay measured from the original. The byte half matters: two models can agree on every field a
// test happens to compare and still not be the same song.
//
// A ROUND TRIP THAT CANNOT FAIL IS NOT A TEST, so the last section tries to break it: it perturbs a
// value in the text and requires the result to DIFFER, and it deletes a token and requires
// `fromMml` to REFUSE. Without those, a `fromMml` that ignored its input and returned the shape
// would pass everything above.
//
// WHAT THIS FILE DOES NOT CATCH. Measured rather than assumed, and listed because a green run here
// must not be read as more than it is:
//
//   1. IT DOES NOT CHECK THE MML AGAINST BRR890'S COMPILER. The dialect was transcribed from
//      `akao_mml.py::_decompile_ps1_track`, but nothing here feeds the text to that Python program.
//      A token spelling that BRR890 spells differently would round-trip here perfectly. The spelling
//      pins in `testSpellings` are the only guard, and they were written from the same transcription
//      they check — so they catch drift in THIS tree, not a misreading of the handover.
//   2. IT DOES NOT CHECK THE MODEL AGAINST THE FORMAT. `testFixtureSweep` decodes with our decoder
//      and re-encodes with our encoder, so a shared misreading of AKAO cancels out. That is what
//      `tests/akao_encode.cpp` and `tools/vgmref/vgmcompare.py` (0 of 90 divergences against
//      VGMTrans) are for; this file inherits their result and cannot add to it.
//   3. IT DOES NOT TEST A STRUCTURAL EDIT. `fromMml` refuses one, by design — see the header of
//      `mml.h`. So nothing here proves that adding a note, changing a loop count's WIDTH or moving a
//      jump destination works; those need address relocation and are not implemented.
//   4. IT DOES NOT TEST WHAT THE HEADER CARRIES. The serial id, byte size, BCD timestamp, track mask
//      and PPQN are inherited from `shape`, so the round trip is trivially true for them and proves
//      nothing. `#reverb` is the one header field the text genuinely carries, and it IS tested.
//   5. IT DOES NOT TEST OPCODES THE DECODER CANNOT PRODUCE. `testEveryOpcode` covers 0xA0-0xFF
//      minus the twelve bytes the decoder rejects outright (0xE0-0xE7, 0xFA-0xFC, 0xFF) and prints
//      that count, so the gap is a number rather than a belief.
//
// Fixture-free except `testFixtureSweep`, which exits 3 when `FF7PSF` is absent so CTest reports
// SKIP — and a skip is never a pass.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/mml/mml.h"
#include "akseq/psf/psf_file.h"
#include "test_harness.h"

// AUDIT 04 T-16: required, not optional. Without this guard a configure that dropped the definition compiled
// a binary whose fixture path was empty and which then reported SKIP forever.
#ifndef AKSEQ_FIXTURE_DIR
#error "AKSEQ_FIXTURE_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace akao = akseq::codec::akao;
namespace mml = akseq::mml;
namespace fs = std::filesystem;

using akseq::base::Code;
using akseq::base::codeName;
using akseq::chip::test::finish;
using akseq::chip::test::skipUnavailable;

namespace {

// Routed through the shared harness so the closing line reports a real check count — a suite that
// prints "0 checks, 0 failures" reads as green and means nothing.
void fail(const std::string& what) {
  akseq::chip::test::reportFail(__FILE__, __LINE__, what.c_str());
}

void ok(const std::string& what) {
  akseq::chip::test::check(true, __FILE__, __LINE__, what.c_str());
  std::printf("  [ ok ] %s\n", what.c_str());
  std::fflush(stdout);
}

// ---------------------------------------------------------------------------
// Synthetic sequences — the whole suite except the fixture sweep is built from bytes whose meaning
// is known independently of the encoder, so nothing here is checked against itself.
// ---------------------------------------------------------------------------

struct TrackBytes {
  std::vector<std::uint8_t> bytes;
};

// A VERSION_1_0 sequence exactly as docs/02 §2.16 describes it: header, one relative pointer per
// track, then the track bytes back to back. Same construction as tests/akao_encode.cpp, deliberately
// — two independent builders of the same container would be a second thing to keep right.
std::vector<std::uint8_t> buildSequence(std::uint16_t id, std::uint16_t reverb,
                                        const std::vector<TrackBytes>& tracks) {
  const std::uint32_t trackCount = static_cast<std::uint32_t>(tracks.size());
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
  const std::array<std::uint8_t, 6> timestamp{0x96, 0x12, 0x18, 0x22, 0x46, 0x34};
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

// ---------------------------------------------------------------------------
// Comparison: the model, then the bytes
// ---------------------------------------------------------------------------

const char* categoryWord(akao::Category c) { return akao::categoryName(c); }

bool sameModel(const akao::Sequence& a, const akao::Sequence& b, std::string* why) {
  const auto no = [&](std::string text) {
    if (why != nullptr) *why = std::move(text);
    return false;
  };
  if (a.id != b.id) return no("header id");
  if (a.size != b.size) return no("header size");
  if (a.reverbType != b.reverbType) return no("#reverb");
  if (a.trackBits != b.trackBits) return no("header trackBits");
  if (a.length != b.length) return no("header length");
  if (a.ppqn != b.ppqn) return no("header ppqn");
  if (std::memcmp(a.timestamp, b.timestamp, sizeof(a.timestamp)) != 0) return no("timestamp");
  if (a.offset != b.offset) return no("sequence offset");
  if (a.tracks.size() != b.tracks.size()) {
    return no("track count " + std::to_string(a.tracks.size()) + " vs " +
              std::to_string(b.tracks.size()));
  }
  for (std::size_t t = 0; t < a.tracks.size(); ++t) {
    const akao::Track& x = a.tracks[t];
    const akao::Track& y = b.tracks[t];
    const auto at = [&](std::string_view what) {
      return "track " + std::to_string(t + 1) + " " + std::string(what);
    };
    if (x.offset != y.offset) return no(at("start offset"));
    if (x.endTick != y.endTick) return no(at("endTick"));
    if (x.reachedEnd != y.reachedEnd) return no(at("reachedEnd"));
    if (x.loops != y.loops) return no(at("loops"));
    if (x.loopPoint != y.loopPoint) return no(at("loopPoint"));
    if (x.loopEnd != y.loopEnd) return no(at("loopEnd"));
    if (x.notesBeforeOctave != y.notesBeforeOctave) return no(at("notesBeforeOctave"));
    if (x.events.size() != y.events.size()) {
      return no(at("event count " + std::to_string(x.events.size()) + " vs " +
                   std::to_string(y.events.size())));
    }
    for (std::size_t e = 0; e < x.events.size(); ++e) {
      const akao::Event& p = x.events[e];
      const akao::Event& q = y.events[e];
      char buf[192];
      const auto diff = [&](const char* field, long long pv, long long qv) {
        std::snprintf(buf, sizeof(buf), "track %zu event %zu (0x%02X at byte 0x%X) %s: %lld vs %lld",
                      t + 1, e, static_cast<unsigned>(p.opcode), p.offset, field, pv, qv);
        return no(buf);
      };
      if (p.opcode != q.opcode) return diff("opcode", p.opcode, q.opcode);
      if (p.operandBytes != q.operandBytes) return diff("operandBytes", p.operandBytes, q.operandBytes);
      if (p.raw != q.raw) {
        std::snprintf(buf, sizeof(buf),
                      "track %zu event %zu (0x%02X at byte 0x%X) raw: %02X%02X%02X vs %02X%02X%02X",
                      t + 1, e, static_cast<unsigned>(p.opcode), p.offset, p.raw[0], p.raw[1],
                      p.raw[2], q.raw[0], q.raw[1], q.raw[2]);
        return no(buf);
      }
      if (p.offset != q.offset) return diff("offset", p.offset, q.offset);
      if (p.tick != q.tick) return diff("tick", p.tick, q.tick);
      if (p.deltaTime != q.deltaTime) return diff("deltaTime", p.deltaTime, q.deltaTime);
      if (p.duration != q.duration) return diff("duration", p.duration, q.duration);
      if (p.key != q.key) return diff("key", p.key, q.key);
      if (p.operand != q.operand) return diff("operand", p.operand, q.operand);
      if (p.signedOperand != q.signedOperand) return diff("signedOperand", p.signedOperand, q.signedOperand);
      if (p.target != q.target) return diff("target", p.target, q.target);
      if (p.category != q.category) {
        std::snprintf(buf, sizeof(buf), "track %zu event %zu (0x%02X) category: %s vs %s", t + 1, e,
                      static_cast<unsigned>(p.opcode), categoryWord(p.category),
                      categoryWord(q.category));
        return no(buf);
      }
    }
  }
  return true;
}

// Re-encode `seq` from its own model plus the bytes no event claims, and compare with the song's own
// slice of the image. This is gate G2's assertion applied to a sequence that came back from text.
bool sameBytes(const akao::Sequence& seq, std::span<const std::uint8_t> image, std::string* why) {
  auto ranges = akao::measure(seq);
  if (!ranges.ok()) {
    if (why != nullptr) *why = std::string("measure: ") + codeName(ranges.error.code) + ": " + ranges.error.detail;
    return false;
  }
  akao::SourceOverlay overlay;
  overlay.source = image;
  overlay.sourceOffset = seq.offset;
  overlay.ranges = ranges.value;
  auto encoded = akao::encodePreservingSource(seq, overlay);
  if (!encoded.ok()) {
    if (why != nullptr) *why = std::string("encode: ") + codeName(encoded.error.code) + ": " + encoded.error.detail;
    return false;
  }
  const auto original = image.subspan(seq.offset, seq.length);
  if (encoded.value.size() != original.size()) {
    if (why != nullptr) *why = "re-encoded length differs";
    return false;
  }
  for (std::size_t i = 0; i < original.size(); ++i) {
    if (encoded.value[i] != original[i]) {
      char buf[128];
      std::snprintf(buf, sizeof(buf), "byte 0x%zX: got 0x%02X want 0x%02X", i, encoded.value[i],
                    original[i]);
      if (why != nullptr) *why = buf;
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// The one entry point every section uses
// ---------------------------------------------------------------------------

struct Trip {
  bool ok = false;
  std::string why;
  std::string text;
  akao::Sequence out;
};

// sequence -> text -> sequence', asserting both halves: the model and the bytes.
Trip roundTrip(const std::vector<std::uint8_t>& image) {
  Trip trip;
  auto decoded = akao::decode(image, 0x800);
  if (!decoded.ok()) {
    trip.why = "decode: " + decoded.error.detail;
    return trip;
  }
  trip.text = mml::toMml(decoded.value);
  auto reparsed = mml::fromMml(trip.text, decoded.value, image);
  if (!reparsed.ok()) {
    trip.why = std::string("fromMml: ") + codeName(reparsed.error.code) + ": " + reparsed.error.detail;
    return trip;
  }
  std::string modelWhy;
  if (!sameModel(decoded.value, reparsed.value, &modelWhy)) {
    trip.why = "model drift: " + modelWhy;
    return trip;
  }
  std::string byteWhy;
  if (!sameBytes(reparsed.value, image, &byteWhy)) {
    trip.why = "byte drift: " + byteWhy;
    return trip;
  }
  trip.out = std::move(reparsed.value);
  trip.ok = true;
  return trip;
}

// Split the track's text on whitespace. Every token in the control vocabulary is space separated, so
// this is exactly the token list and the pin does not depend on the 96-column wrapping.
std::vector<std::string> tokensOf(std::string_view text) {
  std::vector<std::string> out;
  std::size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])) != 0) ++i;
    const std::size_t start = i;
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])) == 0) ++i;
    if (i > start) out.emplace_back(text.substr(start, i - start));
  }
  return out;
}

// ---------------------------------------------------------------------------
// 1. The spelling pins. The dialect is the interface; this is where it is nailed down.
// ---------------------------------------------------------------------------

void testSpellings() {
  std::printf("\nspellings: the dialect, pinned token by token\n");

  // Notes. The bytes are the arithmetic: opcode = pitchClass * 11 + lengthIndex, so these are known
  // without the decoder and pin the bijection rather than a sample of it.
  //   0x02 -> c  + index 2  -> c4        0x24 -> d+ + index 3  -> d+8
  //   0x90 -> r  + index 1  -> r2        0x8E -> ^  + index 10 -> ^48
  //   0x83 -> 11 + index 10 -> b48, which is a TIE in the model: see the note below.
  const std::vector<std::uint8_t> notes{0xA5, 0x04, 0x02, 0x24, 0x90, 0x8E, 0x83, 0xA0};
  const std::vector<std::uint8_t> noteImage = buildSequence(1, 0, {TrackBytes{notes}});
  auto noteSeq = akao::decode(noteImage, 0x800);
  if (!noteSeq.ok()) {
    fail(std::string("notes decode: ") + noteSeq.error.detail);
    return;
  }
  const std::string noteText = mml::trackToMml(noteSeq.value, 0);
  const std::string wantNotes = "o4 c4d+8r2^48b48 %end\n";
  if (noteText != wantNotes) {
    fail("note spelling: got \"" + noteText + "\" want \"" + wantNotes + "\"");
  } else {
    ok("notes: `o4 c4d+8r2^48b48 %end` (tight between adjacent notes, space before a control)");
  }

  // THE 0x83 EDGE. The arithmetic makes 0x83 pitch class 11 with length index 10, so it prints
  // `b48` — and since the tie boundary was moved from VGMTrans' 0x83 to the arithmetic 0x84 (see the
  // long note in `akao_seq.cpp`, and the 19 chromatic-step occurrences the uncapped census found),
  // the model now agrees with the word: 0x83 IS a b. The text and the model saying the same thing is
  // the point of a view.
  //
  // WHY THIS PIN MATTERS MORE THAN IT LOOKS: the first census that justified the change used
  // `psfinfo --disasm <file>` with no count, which stops after about 1150 events, and it therefore
  // reported that TWO songs contained a 0x83 when the true answer is three. `--disasm <file> N` is
  // the spelling that shows everything.
  const auto& noteEvents = noteSeq.value.tracks[0].events;
  if (noteEvents.size() != 7) {
    fail("notes: expected 7 events (octave, five notes, %end), got " +
         std::to_string(noteEvents.size()));
  } else if (noteEvents[5].opcode != 0x83 || noteEvents[5].category != akao::Category::Note ||
             noteEvents[5].key != 59 || noteEvents[5].deltaTime != 4) {
    fail("0x83 must decode as the Note b (key 59 at o4, 4 ticks) and print as `b48`");
  } else {
    ok("0x83 is the Note b (key 59) and prints `b48`: the tie boundary is 0x84, not VGMTrans' 0x83");
  }
  if (noteEvents.size() == 7 &&
      (noteEvents[4].opcode != 0x8E || noteEvents[4].category != akao::Category::Tie)) {
    fail("0x8E must stay a Tie: the split is 0x84 and the rest is 0x8F");
  }

  // The control vocabulary, one event per case, with every merged pair spelled out.
  const std::vector<std::uint8_t> controls{
      0xA1, 0x2A,                    // @0x2A
      0xA3, 0x64,                    // v100   (Volume; NOT the FF7 %x swap — see mml.h)
      0xA8, 0x50,                    // %x80   (Expression)
      0xA9, 0x10, 0x40,              // %x16,64
      0xAA, 0x40,                    // p64
      0xAB, 0x0C, 0x50,              // p12,80
      0xAC, 0x10,                    // %c16
      0xAD, 0x1F,                    // %A31
      0xAE, 0x10,                    // %D16
      0xAF, 0x0A,                    // %SL10
      0xB0, 0x10, 0x08,              // %D16,8
      0xB1, 0x0C,                    // %SR12
      0xB2, 0x1E,                    // %R30
      0xB3,                          // %A
      0xB4, 0x30, 0x01, 0x06, 0xB5, 0x0A,  // m48,1,6,10  (the dominant vibrato)
      0xB6,                          // m
      0xB7, 0x01,                    // %AM1
      0xB8, 0x01, 0x02, 0x03, 0xB9, 0x04,  // v1,2,3,4
      0xBA,                          // v
      0xBB, 0x02,                    // %SM2
      0xBC, 0x0C, 0x08, 0xBD, 0x04,  // p12,8,4
      0xBE,                          // p
      0xBF, 0x03,                    // %RM3
      0xC0, 0xFB,                    // %K-5
      0xC1, 0x02,                    // %k2
      0xC2,                          // %r1
      0xC3,                          // %r0
      0xC4, 0xAC, 0x20,              // %n1,32
      0xC5,                          // %n0
      0xC6,                          // %f1
      0xC7,                          // %f0
      0xCB,                          // %reset
      0xCC,                          // %s1
      0xCD,                          // %s0
      0xCE, 0x0A,                    // %N10
      0xCF, 0x0B,                    // %NR11
      0xD0,                          // %l1
      0xD1,                          // %l0
      0xD2, 0x05,                    // %F5
      0xD3, 0x06,                    // %FR6
      0xD8, 0xFD,                    // %P-3
      0xD9, 0x03,                    // %p3
      0xDA, 0x0A,                    // %po10
      0xDB,                          // %po
      0xDD, 0x02, 0x03,              // M2,3
      0xDE, 0x04, 0x05,              // V4,5
      0xDF, 0x06, 0x07,              // P6,7
      0xE8, 0x64, 0xC8,              // t51300 (u16le 0xC864)
      0xE9, 0x04, 0xC8, 0x00,        // t4,200
      0xEA, 0x00, 0x20,              // %rv0x0020 — BIG endian, per the handover
      0xEB, 0x20, 0x00, 0x30,        // %rv0x20,0x0030
      0xFD, 0x18, 0x04,              // %ts24,4
      0xFE, 0x2A, 0x01,              // %bar0x012A (u16le 0x012A)
      0xF2, 0x2A,                    // @@0x2A
      0xF9,                          // @-
      0xA0,                          // %end
  };
  const std::vector<std::uint8_t> controlImage = buildSequence(1, 3, {TrackBytes{controls}});
  auto controlSeq = akao::decode(controlImage, 0x800);
  if (!controlSeq.ok()) {
    fail(std::string("controls decode: ") + controlSeq.error.detail);
    return;
  }
  const std::vector<std::string> want{
      "@0x2A", "v100",   "%x80",     "%x16,64",  "p64",      "p12,80",   "%c16",     "%A31",
      "%D16",  "%SL10",  "%D16,8",   "%SR12",    "%R30",     "%A",       "m48,1,6,10", "m",
      "%AM1",  "v1,2,3,4", "v",      "%SM2",     "p12,8,4",  "p",        "%RM3",     "%K-5",
      "%k2",   "%r1",    "%r0",      "%n1,32",   "%n0",      "%f1",      "%f0",      "%reset",
      "%s1",   "%s0",    "%N10",     "%NR11",    "%l1",      "%l0",      "%F5",      "%FR6",
      "%P-3",  "%p3",    "%po10",    "%po",      "M2,3",     "V4,5",     "P6,7",     "t51300",
      "t4,200", "%rv0x0020", "%rv0x20,0x0030", "%ts24,4", "%bar0x012A", "@@0x2A", "@-"};

  const std::string controlText = mml::trackToMml(controlSeq.value, 0);
  const std::vector<std::string> got = tokensOf(controlText);
  if (got.size() != want.size() + 1) {  // + `%end`
    fail("control token count: got " + std::to_string(got.size()) + " want " +
         std::to_string(want.size() + 1));
  } else {
    std::size_t bad = 0;
    for (std::size_t i = 0; i < want.size(); ++i) {
      if (got[i] != want[i]) {
        fail("token " + std::to_string(i) + ": got \"" + got[i] + "\" want \"" + want[i] + "\"");
        ++bad;
      }
    }
    if (got.back() != "%end") fail("the last token must be `%end`, got \"" + got.back() + "\"");
    if (bad == 0 && got.back() == "%end") {
      ok("all " + std::to_string(want.size() + 1) + " control tokens spell as the dialect says");
    }
  }

  // The big-endian reverb word, checked at the BYTE level rather than through the text, because the
  // handover calls this out as the one word in the format that is not little-endian.
  const auto& cevents = controlSeq.value.tracks[0].events;
  bool sawReverbDepth = false;
  for (const auto& e : cevents) {
    if (e.opcode == 0xEA) {
      sawReverbDepth = e.raw[0] == 0x00 && e.raw[1] == 0x20 && e.operand == 0x2000;
    }
  }
  if (!sawReverbDepth) {
    fail("0xEA 0x00 0x20 must read as the big-endian word 0x0020");
  } else {
    ok("0xEA is big-endian: bytes 00 20 read as 0x0020, printed `%rv0x0020`");
  }

  // A2 is the divergence this project deliberately does NOT resolve. Our decoder (VGMTrans) reads
  // one operand; BRR890 writes three bytes and reads the note byte as A2's second operand. The raw
  // spelling is what keeps the text neutral about which reading is right.
  const std::vector<std::uint8_t> a2Track{0xA2, 0x30, 0x00, 0xA0};
  const std::vector<std::uint8_t> a2Image = buildSequence(1, 0, {TrackBytes{a2Track}});
  auto a2Seq = akao::decode(a2Image, 0x800);
  if (!a2Seq.ok()) {
    fail(std::string("0xA2 probe decode: ") + a2Seq.error.detail);
  } else {
    const std::string text = mml::trackToMml(a2Seq.value, 0);
    if (text != "$A2 48 c1 %end\n") {
      fail("0xA2 must print as the raw pair `$A2 48` followed by the note `c1`; got \"" + text + "\"");
    } else {
      ok("0xA2 prints raw (`$A2 48 c1 %end`) — our decoder's one-operand split, not BRR890's two");
    }
  }

  // The alternate key-on pair: a program change immediately followed by 0xF8 is ONE token in
  // BRR890's dialect (`@N,depth`, handover §7). 48 events in the fixture set arrive this way and
  // none arrives bare, which is why the merged form is the one that matters.
  const std::vector<std::uint8_t> altTrack{
      0xA1, 0x2A, 0xF8, 0x05,        // @0x2A,5    (A1 then F8)
      0xF2, 0x2A, 0xF8, 0x06,        // @@0x2A,6   (F2 then F8)
      0xA1, 0x2B,                    // @0x2B      (a bare program change, so the merge is optional)
      0xA0,
  };
  const std::vector<std::uint8_t> altImage = buildSequence(1, 0, {TrackBytes{altTrack}});
  auto altSeq = akao::decode(altImage, 0x800);
  if (!altSeq.ok()) {
    fail(std::string("alternate key-on probe decode: ") + altSeq.error.detail);
  } else {
    const std::string text = mml::trackToMml(altSeq.value, 0);
    const std::vector<std::string> got3 = tokensOf(text);
    const std::vector<std::string> want3{"@0x2A,5", "@@0x2A,6", "@0x2B", "%end"};
    if (got3 != want3) {
      fail("alternate key-on must merge as `@0x2A,5 @@0x2A,6 @0x2B %end`; got \"" + text + "\"");
    } else {
      ok("A1/F2 followed by 0xF8 merges to `@0xNN,D`, and a bare program change stays `@0xNN`");
    }
  }
}

// ---------------------------------------------------------------------------
// 2. The token spans, which are what the MML tab highlights.
//
// The span list is produced by the same pass as the text, and the property that makes a highlight
// honest is that a span's byte range really is one token in the text it came with. This checks that
// against the text rather than against the emitter's own arithmetic - so a wrap change that moved the
// characters without moving the offsets would fail here.
// ---------------------------------------------------------------------------

void testTokenSpans() {
  std::printf("\ntoken spans: the highlight's byte ranges must be the tokens they name\n");

  // A three-track sequence with a merged pair, a loop and a jump, so the map is exercised on the
  // tokens that are not one event apiece.
  const std::vector<std::uint8_t> t1{0xA5, 0x04, 0x02, 0x13, 0xB4, 0x30, 0x01, 0x06, 0xB5, 0x0A, 0xA0};
  const std::vector<std::uint8_t> t2{0xC8, 0x02, 0x02, 0xC9, 0x03, 0xA0};
  const std::vector<std::uint8_t> t3{0xA5, 0x05, 0x1C, 0xA6, 0x1C, 0xA0};
  const std::vector<std::uint8_t> image = buildSequence(1, 2, {TrackBytes{t1}, TrackBytes{t2}, TrackBytes{t3}});
  auto decoded = akao::decode(image, 0x800);
  if (!decoded.ok()) {
    fail(std::string("span probe decode: ") + decoded.error.detail);
    return;
  }
  std::vector<mml::MmlTokenSpan> spans;
  const std::string text = mml::toMml(decoded.value, &spans);

  // The plain call must produce the same text, or the spans came from a different pass.
  if (text != mml::toMml(decoded.value)) {
    fail("toMml with spans returned different text from toMml without them");
    return;
  }
  if (spans.empty()) {
    fail("no token spans were produced for a 3-track sequence");
    return;
  }

  std::size_t tokensInTracks = 0;
  for (const auto& track : decoded.value.tracks) {
    for (std::size_t i = 0; i < track.events.size();) {
      const std::uint8_t op = track.events[i].opcode;
      const bool merged = (op == 0xB4 && i + 1 < track.events.size() &&
                           track.events[i + 1].opcode == 0xB5) ||
                          (op == 0xB8 && i + 1 < track.events.size() &&
                           track.events[i + 1].opcode == 0xB9) ||
                          (op == 0xBC && i + 1 < track.events.size() &&
                           track.events[i + 1].opcode == 0xBD) ||
                          (op == 0xC4 && i + 1 < track.events.size() &&
                           track.events[i + 1].opcode == 0xAC) ||
                          ((op == 0xA1 || op == 0xF2) && i + 1 < track.events.size() &&
                           track.events[i + 1].opcode == 0xF8);
      i += merged ? 2 : 1;
      ++tokensInTracks;
    }
  }
  AKSEQ_CHECK_EQ(spans.size(), tokensInTracks);

  bool ordered = true;
  bool oneTokenEach = true;
  std::size_t emptyRanges = 0;
  for (std::size_t i = 0; i < spans.size(); ++i) {
    if (spans[i].end <= spans[i].begin || spans[i].end > text.size()) ++emptyRanges;
    if (i > 0 && spans[i].begin < spans[i - 1].end) ordered = false;
    // A SPAN MUST NOT CONTAIN WHITESPACE OR A NEWLINE: it names one token, and the emitter only ever
    // wraps BETWEEN tokens, so a range that straddles a break is a range that has drifted.
    const std::string_view piece(text.data() + spans[i].begin, spans[i].end - spans[i].begin);
    if (piece.empty()) continue;
    for (char c : piece) {
      if (c == '\n' || c == ' ' || c == '\t') oneTokenEach = false;
    }
  }
  AKSEQ_CHECK_EQ(emptyRanges, 0u);
  AKSEQ_CHECK(ordered);
  AKSEQ_CHECK(oneTokenEach);

  // THE RANGES COVER A TRACK'S TIMELINE WITHOUT A HOLE. They do not abut one-for-one, and that is
  // deliberate: several tokens can share a tick (a track opens with `o4` and its first note both at
  // tick 0), so a group of them has the SAME range and the highlight lights the whole group. What
  // must hold is that every tick from the first token to the track's end is inside some token's range,
  // so the highlight never goes blank while the music is still playing.
  bool covers = true;
  for (std::size_t i = 0; i < spans.size();) {
    const int track = spans[i].track;
    std::int32_t covered = spans[i].startTick;
    std::size_t j = i;
    while (j < spans.size() && spans[j].track == track) {
      if (spans[j].startTick > covered) covers = false;      // a gap in the coverage
      if (spans[j].endTick > covered) covered = spans[j].endTick;
      ++j;
    }
    const std::int32_t trackEnd = decoded.value.tracks[static_cast<std::size_t>(track)].endTick;
    if (covered < trackEnd) covers = false;                  // the tail is not covered
    i = j;
  }
  AKSEQ_CHECK(covers);
  bool nonEmpty = true;
  for (const auto& span : spans) {
    if (span.endTick <= span.startTick) nonEmpty = false;
  }
  AKSEQ_CHECK(nonEmpty);

  // AND A SIMULTANEOUS GROUP IS LIT TOGETHER, which is the property the first version of this rule
  // got wrong: track 1 opens with `o4` and `c4` at the same tick, and both must be current there.
  std::size_t litAtZero = 0;
  for (const auto& span : spans) {
    if (span.track == 0 && span.startTick == 0 && span.endTick > 0) ++litAtZero;
  }
  AKSEQ_CHECK(litAtZero >= 2);

  // EVERY TRACK THAT HAS TOKENS IS REPRESENTED, so a track cannot silently produce no spans.
  std::vector<int> tracksSeen;
  for (const auto& span : spans) {
    if (tracksSeen.empty() || tracksSeen.back() != span.track) tracksSeen.push_back(span.track);
  }
  AKSEQ_CHECK_EQ(tracksSeen.size(), decoded.value.tracks.size());

  if (spans.size() >= 4) {
    const auto& s = spans[3];
    std::printf("        span 3: ticks %d..%d  bytes [%zu,%zu) = \"%s\"\n", s.startTick, s.endTick,
                s.begin, s.end, std::string(text.substr(s.begin, s.end - s.begin)).c_str());
  }
}

// ---------------------------------------------------------------------------
// 3. Every opcode the decoder can produce, round-tripped.
//
// The layout is chosen so the walk always terminates and every event lands inside the track:
//
//     [ C8, A5 04, <opcode> <operands>, A0 ]
//
// `C8` first means `CA`'s back-edge and any zeroed branch destination land on an already-visited
// byte instead of walking the sequence header, and a zero relative offset makes every branch fall
// through to the trailing `A0`. Nothing here is a claim about the format — it is a harness that
// gets each opcode into a model so the text can be checked against it.
// ---------------------------------------------------------------------------

void testEveryOpcode() {
  std::printf("\nevery opcode: the harness that covers the whole table\n");

  std::size_t exercised = 0;
  std::size_t undecodable = 0;
  std::size_t mismatched = 0;
  std::vector<unsigned> undecodableOpcodes;

  for (unsigned opcode = 0xA0; opcode <= 0xFF; ++opcode) {
    // The operand count is the DECODER's, read back out of the decoded model rather than copied —
    // so this loop cannot silently use a stale width.
    std::vector<std::uint8_t> probe{0xC8, 0xA5, 0x04, static_cast<std::uint8_t>(opcode)};
    for (int pad = 0; pad < 4; ++pad) probe.push_back(0x00);
    probe.push_back(0xA0);
    // The first decode tells us the width the decoder assigns; then rebuild with exactly that many
    // filler bytes so the next event is the terminator. The opcode under test is events[2] — the
    // track starts with 0xC8 and 0xA5, and reading events[1] instead was the harness's own first bug
    // (it read 0xA5's width for every opcode, which is why the 2- and 3-operand cases fell over).
    auto first = akao::decode(buildSequence(1, 0, {TrackBytes{probe}}), 0x800);
    if (!first.ok() || first.value.tracks.size() != 1 || first.value.tracks[0].events.size() < 3) {
      ++undecodable;
      undecodableOpcodes.push_back(opcode);
      continue;
    }
    const std::uint8_t width = first.value.tracks[0].events[2].operandBytes;
    std::vector<std::uint8_t> track{0xC8, 0xA5, 0x04, static_cast<std::uint8_t>(opcode)};
    for (std::uint8_t i = 0; i < width; ++i) track.push_back(0x00);
    track.push_back(0xA0);

    const std::vector<std::uint8_t> image = buildSequence(1, 0, {TrackBytes{track}});
    const Trip trip = roundTrip(image);
    if (!trip.ok) {
      ++mismatched;
      char buf[24];
      std::snprintf(buf, sizeof(buf), "0x%02X", opcode);
      fail(std::string("opcode ") + buf + ": " + trip.why);
    } else {
      ++exercised;
    }
  }

  ok(std::to_string(exercised) + " of 96 opcodes in 0xA0-0xFF round-trip exactly (model and bytes)");
  std::printf("        %zu opcode(s) the decoder cannot produce at all, so no text exists for "
              "them:", undecodable);
  for (unsigned op : undecodableOpcodes) std::printf(" 0x%02X", op);
  std::printf("\n");
  if (mismatched != 0) fail(std::to_string(mismatched) + " opcode(s) failed the round trip");
}

// ---------------------------------------------------------------------------
// 3. Several tracks, and a jump whose destination is a real forward address.
// ---------------------------------------------------------------------------

void testMultiTrackAndJump() {
  std::printf("\nstructure: several tracks, a jump, and a counted loop\n");

  // Track 1 has a forward jump: the walk leaves a hole, so the model's events are NOT a contiguous
  // byte run from the track start. That is the case a naive "write the tokens back to back"
  // implementation gets wrong, and it is why `fromMml` places each event at the offset the model
  // gives it rather than at a running cursor.
  const std::vector<std::uint8_t> t1{
      0xA5, 0x04,        // o4
      0x02,              // c4
      0xEE, 0x02, 0x00,  // %jump -> over the next byte
      0xA0,              // (the skipped byte, still source data)
      0x02,              // c4
      0xA0,              // %end
  };
  const std::vector<std::uint8_t> t2{
      0xA5, 0x05,                                     // o5
      0xC8,                                           // [
      0x02, 0x13,                                     // c4 e4
      0xC9, 0x03,                                     // ]3
      0xCC,                                           // %s1
      0x1C,                                           // d1 ... 0x1C = d + index 6 -> 64
      0xCD,                                           // %s0
      0xA6, 0xA6, 0xA7,                               // > > <
      0xA0,                                           // %end
  };
  const std::vector<std::uint8_t> image = buildSequence(9, 5, {TrackBytes{t1}, TrackBytes{t2}});

  const Trip trip = roundTrip(image);
  if (!trip.ok) {
    fail("multi-track round trip: " + trip.why);
    return;
  }
  const akao::Sequence& seq = trip.out;
  if (seq.tracks.size() != 2) {
    fail("expected 2 tracks, got " + std::to_string(seq.tracks.size()));
    return;
  }
  const std::string text = mml::toMml(seq);
  bool headerOk = text.rfind("#MML 1", 0) == 0;
  bool reverbOk = text.find("#reverb 5") != std::string::npos;
  bool jumpOk = text.find("%jump") != std::string::npos;
  bool loopOk = text.find('[') != std::string::npos && text.find("]3") != std::string::npos;
  if (!headerOk) fail("the document must begin with #MML 1");
  if (!reverbOk) fail("#reverb 5 must appear and survive the round trip");
  if (!jumpOk) fail("the forward jump must print as %jump with a resolved destination");
  if (!loopOk) fail("the counted loop must print as [ ... ]3");
  if (headerOk && reverbOk && jumpOk && loopOk) {
    ok("2 tracks, a forward jump over a hole, a counted loop, reverb and octave arrows");
  }
}

// ---------------------------------------------------------------------------
// 4. The comments are content-free, and the header the text cannot carry is inherited.
// ---------------------------------------------------------------------------

void testCommentsAndHeader() {
  std::printf("\ncomments and the inherited header\n");

  const std::vector<std::uint8_t> track{0xA5, 0x04, 0x02, 0x13, 0xA0};
  const std::vector<std::uint8_t> image = buildSequence(4, 2, {TrackBytes{track}});
  auto decoded = akao::decode(image, 0x800);
  if (!decoded.ok()) {
    fail(std::string("decode: ") + decoded.error.detail);
    return;
  }

  // Brace comments nest the way BRR890's do, `//` and `;` run to end of line, and none of the three
  // may change a single byte. The generated document's own `{ ... }` header comment is the reason
  // this matters: a comment that leaked into the model would be invisible in the audio.
  std::string text = mml::toMml(decoded.value);
  text.insert(text.find('\n') + 1, "{ outer { inner } still a comment } // and this;\n");
  auto reparsed = mml::fromMml(text, decoded.value, image);
  if (!reparsed.ok()) {
    fail("comments must be content-free: " + reparsed.error.detail);
    return;
  }
  std::string why;
  if (!sameModel(decoded.value, reparsed.value, &why)) {
    fail("comments changed the model: " + why);
    return;
  }
  if (!sameBytes(reparsed.value, image, &why)) {
    fail("comments changed the bytes: " + why);
    return;
  }
  ok("nested braces, // and ; comments are content-free (nested brace handled)");

  // The header fields the text does not carry are inherited from `shape`, so the round trip proves
  // nothing about them. Stated as a check rather than a claim: change the shape's reverb in the text
  // and the header must follow the TEXT, because that is the one header field it does carry.
  std::string reverbText = mml::toMml(decoded.value);
  const std::size_t at = reverbText.find("#reverb 2");
  if (at == std::string::npos) {
    fail("the document should say #reverb 2");
    return;
  }
  reverbText.replace(at, 9, "#reverb 7");
  auto changed = mml::fromMml(reverbText, decoded.value, image);
  if (!changed.ok()) {
    fail("#reverb edit: " + changed.error.detail);
    return;
  }
  if (changed.value.reverbType != 7) {
    fail("#reverb 7 must reach the header, got " + std::to_string(changed.value.reverbType));
    return;
  }
  if (changed.value.id != decoded.value.id ||
      changed.value.trackBits != decoded.value.trackBits) {
    fail("the fields the text does not carry must be inherited unchanged");
    return;
  }
  ok("#reverb reaches the header; id/trackBits/timestamp are inherited (and so untested here)");
}

// ---------------------------------------------------------------------------
// 5. THE NEGATIVE CONTROLS. A round trip that cannot fail is not a test.
// ---------------------------------------------------------------------------

void testTheRoundTripCanFail() {
  std::printf("\nthe round trip can fail (the control that makes the rest mean something)\n");

  const std::vector<std::uint8_t> track{0xA5, 0x04, 0x02, 0x13, 0xA3, 0x64, 0xA0};
  const std::vector<std::uint8_t> image = buildSequence(1, 0, {TrackBytes{track}});
  auto decoded = akao::decode(image, 0x800);
  if (!decoded.ok()) {
    fail(std::string("control decode: ") + decoded.error.detail);
    return;
  }
  const std::string text = mml::toMml(decoded.value);
  if (text.find("v100") == std::string::npos) {
    fail("the control sequence should contain `v100`; got:\n" + text);
    return;
  }

  // (a) A VALUE EDIT must be accepted AND must actually change something. If `fromMml` returned the
  //     shape unchanged, this would report "no difference" and fail — which is the whole point.
  std::string valueEdit = text;
  valueEdit.replace(valueEdit.find("v100"), 4, "v42");
  auto valued = mml::fromMml(valueEdit, decoded.value, image);
  if (!valued.ok()) {
    fail("a same-width value edit must be accepted: " + valued.error.detail);
  } else {
    bool differs = !sameModel(decoded.value, valued.value, nullptr);
    bool volumeIs42 = false;
    for (const auto& e : valued.value.tracks[0].events) {
      if (e.opcode == 0xA3 && e.raw[0] == 42) volumeIs42 = true;
    }
    if (!differs || !volumeIs42) {
      fail("`v100` -> `v42` must change the model (a round trip that cannot fail is not a test)");
    } else {
      ok("`v100` -> `v42` changes the model: the value edit lands in the sequence");
    }
  }

  // (b) A NOTE EDIT, checked at the byte level: c4 -> c8 is the same width and must rewrite one byte.
  std::string noteEdit = text;
  const std::size_t c4 = noteEdit.find(" c4");
  if (c4 == std::string::npos) {
    fail("the control sequence should contain `c4`");
  } else {
    noteEdit.replace(c4 + 1, 2, "c8");
    auto noted = mml::fromMml(noteEdit, decoded.value, image);
    if (!noted.ok()) {
      fail("a same-width note edit must be accepted: " + noted.error.detail);
    } else {
      bool byte42 = false;
      for (const auto& e : noted.value.tracks[0].events) {
        if (e.category == akao::Category::Note && e.opcode == 0x03) byte42 = true;  // c, index 3
      }
      if (!byte42) fail("`c4` -> `c8` must write note byte 0x03");
      else ok("`c4` -> `c8` writes note byte 0x03: notes are editable, not just re-readable");
    }
  }

  // (c) A STRUCTURAL EDIT must be REFUSED, and the refusal must name the reason. Deleting a whole
  //     token is what a user would do first when trying to remove a note, and it is exactly the case
  //     address relocation would have to make safe.
  std::string deleted = text;
  deleted.replace(deleted.find("v100 "), 5, "");
  auto refused = mml::fromMml(deleted, decoded.value, image);
  if (refused.ok()) {
    fail("deleting a token must be refused, not silently accepted");
  } else if (refused.error.code != Code::UnsupportedValue) {
    fail(std::string("deleting a token must fail with UnsupportedValue, got ") +
         codeName(refused.error.code));
  } else if (refused.error.detail.find("relocat") == std::string::npos) {
    fail("the refusal must say relocation is the missing piece; got: " + refused.error.detail);
  } else {
    ok("deleting a token is refused with UnsupportedValue and a relocation message");
  }

  // (d) A TOKEN OF THE WRONG WIDTH must be refused for the same reason.
  std::string widened = text;
  widened.replace(widened.find("v100"), 4, "%rv0x0020");
  auto widthRefused = mml::fromMml(widened, decoded.value, image);
  if (widthRefused.ok()) {
    fail("a width-changing token must be refused");
  } else {
    ok("a width-changing token is refused (opcode 0xA3 vs 0xEA at the same event slot)");
  }

  // (e) RUBBISH must fail loudly rather than producing a plausible song.
  for (const std::string& rubbish :
       {std::string(), std::string("#track 1\nc4\n"), std::string("#MML 2\n#track 1\nc4\n"),
        std::string("#MML 1\n#track 1\nzzz\n"), std::string("#MML 1\n#track 1\nc\n"),
        std::string("#MML 1\n#track 9\nc4\n")}) {
    auto bad = mml::fromMml(rubbish, decoded.value, image);
    if (bad.ok()) {
      fail("garbage text was accepted: \"" + rubbish + "\"");
      return;
    }
  }
  ok("empty text, a missing/unsupported tag, an unknown word, a note with no length and a bad "
     "#track are all refused");
}

// ---------------------------------------------------------------------------
// 6. The fixtures: 90 songs, both halves of the round trip, plus an opcode census.
// ---------------------------------------------------------------------------

#ifdef AKSEQ_FIXTURE_DIR
std::string g_fixtureDir = AKSEQ_FIXTURE_DIR;
#else
std::string g_fixtureDir = "FF7PSF";
#endif

std::string lowered(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

void testFixtureSweep() {
  std::printf("\nfixtures: every song, text and bytes\n");

  const fs::path dir = g_fixtureDir;
  if (!fs::exists(dir)) {
    skipUnavailable("test_mml_roundtrip", "FF7PSF is absent; the round trip is fixture-free above");
  }
  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (entry.is_regular_file() && lowered(entry.path().extension().string()) == ".minipsf") {
      files.push_back(entry.path());
    }
  }
  std::sort(files.begin(), files.end());
  if (files.empty()) {
    skipUnavailable("test_mml_roundtrip", "no .minipsf fixtures found");
  }

  std::size_t songs = 0;
  std::size_t bad = 0;
  std::size_t events = 0;
  std::size_t rawEvents = 0;
  std::array<bool, 256> seen{};
  std::array<bool, 256> rawOnly{};
  std::array<bool, 256> mergedSecond{};

  // Which opcodes print as a `$XX` token of their OWN, and which of those are nevertheless absorbed
  // into a preceding merged token when the pair is adjacent. Without the second column the census
  // reads "0xF8 raw" for a byte that never actually appears raw in the fixture text.
  const auto isMergedSecond = [](std::uint8_t prev, std::uint8_t op) {
    return (prev == 0xB4 && op == 0xB5) || (prev == 0xB8 && op == 0xB9) ||
           (prev == 0xBC && op == 0xBD) || (prev == 0xC4 && op == 0xAC) ||
           ((prev == 0xA1 || prev == 0xF2) && op == 0xF8);
  };

  for (const fs::path& file : files) {
    const std::string name = file.filename().string();
    auto chain = akseq::psf::loadChain(file);
    if (!chain.ok()) {
      fail(name + ": chain: " + chain.error.detail);
      ++bad;
      continue;
    }
    auto program = akseq::psf::flatten(chain.value);
    if (!program.ok()) {
      fail(name + ": flatten: " + program.error.detail);
      ++bad;
      continue;
    }
    const std::span<const std::uint8_t> image(program.value.image);
    auto decoded = akao::decode(image, program.value.loadVma);
    if (!decoded.ok()) {
      fail(name + ": decode: " + decoded.error.detail);
      ++bad;
      continue;
    }

    // Census before the round trip, so a failure still reports what was covered.
    for (std::size_t t = 0; t < decoded.value.tracks.size(); ++t) {
      const auto& evs = decoded.value.tracks[t].events;
      for (std::size_t e = 0; e < evs.size(); ++e) {
        const std::uint8_t op = evs[e].opcode;
        if (op <= 0x99) continue;
        if (e > 0 && isMergedSecond(evs[e - 1].opcode, op)) mergedSecond[op] = true;
        if (seen[op]) continue;
        seen[op] = true;
        const std::string token = mml::eventToMml(decoded.value, t, e);
        rawOnly[op] = !token.empty() && token.front() == '$';
      }
    }

    std::string text = mml::toMml(decoded.value);
    auto reparsed = mml::fromMml(text, decoded.value, image);
    if (!reparsed.ok()) {
      fail(name + ": fromMml: " + codeName(reparsed.error.code) + ": " + reparsed.error.detail);
      ++bad;
      continue;
    }
    std::string why;
    if (!sameModel(decoded.value, reparsed.value, &why)) {
      fail(name + ": model drift: " + why);
      ++bad;
      continue;
    }
    if (!sameBytes(reparsed.value, image, &why)) {
      fail(name + ": byte drift: " + why);
      ++bad;
      continue;
    }

    ++songs;
    for (std::size_t t = 0; t < decoded.value.tracks.size(); ++t) {
      const auto& evs = decoded.value.tracks[t].events;
      for (std::size_t e = 0; e < evs.size(); ++e) {
        events += 1;
        if (evs[e].opcode <= 0x99) continue;
        // A raw token is what the text shows. Classified per EVENT rather than per distinct opcode,
        // so the count is honest about the merged pairs (one printed token, two events).
        const std::string token = mml::eventToMml(decoded.value, t, e);
        if (!token.empty() && token.front() == '$') ++rawEvents;
      }
    }
  }

  std::size_t named = 0;
  std::size_t rawShown = 0;
  std::printf("        control opcodes the sweep met (%zu total events):\n", events);
  for (unsigned op = 0xA0; op <= 0xFF; ++op) {
    if (!seen[op]) continue;
    if (rawOnly[op]) {
      ++rawShown;
      std::printf("          0x%02X raw%s\n", op,
                  mergedSecond[op] ? "  (but absorbed into the preceding token when adjacent)" : "");
    } else {
      ++named;
    }
  }
  std::printf("        %zu opcodes shown by name, %zu whose own token is raw; %zu raw events of "
              "%zu\n",
              named, rawShown, rawEvents, events);

  if (bad != 0) {
    fail(std::to_string(bad) + " of " + std::to_string(files.size()) + " song(s) failed");
  } else {
    ok(std::to_string(songs) + " of " + std::to_string(files.size()) +
       " songs round-trip exactly, text and bytes");
  }
}

}  // namespace

int main() {
  std::printf("test_mml_roundtrip: MML is a view of the sequence model, both ways\n");

  testSpellings();
  testTokenSpans();
  testEveryOpcode();
  testMultiTrackAndJump();
  testCommentsAndHeader();
  testTheRoundTripCanFail();
  testFixtureSweep();

  return finish("test_mml_roundtrip");
}
