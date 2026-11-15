// Akao Sequencer — MM9 Wii JAudio2 RSEQ decoder tests.
//
// TWO PARTS:
//   1. SYNTHETIC, ALWAYS. Hand-built RSEQ byte arrays: the container's named refusals, the preamble
//      grammar, notes/rests/tempo/program/call/return/jump/loop, determinism. No game data.
//   2. ORACLE, FIXTURE-GATED. Decodes the extracted MM9 sequence members and mechanically compares them
//      to the user's MIDI oracle (`I:\music work\mm9_sequences\SEQ_*.mid`, parsed here with a
//      self-contained SMF reader — no external library). Returns 3 = SKIP when the fixtures are absent.
//
// Fixture paths, both overridable:
//   AKSEQ_MM9_BRSAR_DIR   the extracted RSEQ bodies   (default: scratch/mm9/brsar, relative to the cwd)
//   AKSEQ_MM9_MIDI_DIR    the MIDI oracle folder      (default: I:\music work\mm9_sequences)
//
// MEASURED ORACLE RESULT (2026-11-14, the numbers this test pins): 110 of the 132 members have a MIDI,
// and those 110 decode 33,845 notes (all 132 decode 35,045); 33,071 match the SMF on (tick, pitch,
// velocity, gate); 100 of the 110 songs are identical as note sets. The ten that are not are classified
// per song in the table this test prints — six differ by exactly one note (a 3-tick pickup in the SMF
// that the game's converter snapped to tick 0 with the note-off unchanged), three are songs whose SMF
// carries parts the game sequence does not, and SEQ_WILY2_S1's MIDI is a different arrangement.
//
// The check is sensitive: flipping the measured rule that a NOTE does not advance the clock (only a rest
// does) to the GC-BMS convention that a note advances it by its gate drops the result from 33,071/33,845
// exact and 100 identical songs to 402/33,845 and 5 identical songs (`scratch/mm9/rseq/sensitivity.py`).
//
// Build (no shared CMake target is added, so this compiles directly):
//   cmd /c "vcvars64.bat && cl /nologo /std:c++20 /EHsc /W4 /permissive- /I core\include
//           /Fe:tests\mm9_rseq.exe tests\mm9_rseq.cpp core\src\codec\wii\rseq.cpp"

// getenv is the fixture switch; the CRT's deprecation warning is not a defect in a test, so the define
// has to precede every CRT header (the test is also meant to compile standalone with the command above).
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "akseq/codec/wii/rseq.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using akseq::codec::wii::Code;
using akseq::codec::wii::decodeRseq;
using akseq::codec::wii::opcodeName;
using akseq::codec::wii::operandCount;
using akseq::codec::wii::RseqOptions;
using akseq::codec::wii::RseqSequence;

int gFailures = 0;
int gChecks = 0;

#define CHECK(cond)                                                                  \
  do {                                                                               \
    ++gChecks;                                                                       \
    if (!(cond)) {                                                                   \
      ++gFailures;                                                                   \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                    \
    }                                                                                \
  } while (false)

#define CHECK_MSG(cond, msg)                                                         \
  do {                                                                               \
    ++gChecks;                                                                       \
    if (!(cond)) {                                                                   \
      ++gFailures;                                                                   \
      std::printf("FAIL %s:%d  %s  [%s]\n", __FILE__, __LINE__, #cond, msg);         \
    }                                                                                \
  } while (false)

// ---------------------------------------------------------------------------------------------------
// A hand-built RSEQ: preamble + track table + per-track streams, then the container around them.
// ---------------------------------------------------------------------------------------------------

class RseqBuilder {
 public:
  // --- payload emission -------------------------------------------------------------------------
  void raw(std::initializer_list<std::uint8_t> bytes) {
    payload_.insert(payload_.end(), bytes.begin(), bytes.end());
  }
  void byte(std::uint8_t value) { payload_.push_back(value); }
  void be16(std::uint16_t value) {
    payload_.push_back(static_cast<std::uint8_t>(value >> 8));
    payload_.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }
  void be24(std::uint32_t value) {
    payload_.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    payload_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    payload_.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }
  void vlq(std::uint32_t value) {
    std::array<std::uint8_t, 5> groups{};
    int n = 0;
    do {
      groups[static_cast<std::size_t>(n++)] = static_cast<std::uint8_t>(value & 0x7Fu);
      value >>= 7;
    } while (value != 0);
    for (int i = n - 1; i >= 0; --i) {
      const auto b = groups[static_cast<std::size_t>(i)];
      payload_.push_back(static_cast<std::uint8_t>(i == 0 ? b : (b | 0x80u)));
    }
  }
  void note(std::uint8_t pitch, std::uint8_t velocity, std::uint32_t gate) {
    byte(pitch);
    byte(velocity);
    vlq(gate);
  }
  void rest(std::uint32_t ticks) {
    byte(0x80);
    vlq(ticks);
  }
  void tempo(std::uint16_t bpm) {
    byte(0xE1);
    be16(bpm);
  }
  void program(std::uint8_t value) {
    byte(0x81);
    byte(value);
  }
  void param(std::uint8_t opcode, std::uint8_t value) {
    byte(opcode);
    byte(value);
  }
  void jump(std::uint32_t target) {
    byte(0x89);
    be24(target);
  }
  void call(std::uint32_t target) {
    byte(0x8A);
    be24(target);
  }
  void ret() { byte(0xFD); }
  void fin() { byte(0xFF); }
  void openTrack(std::uint8_t id, std::uint32_t offset) {
    byte(0x88);
    byte(id);
    be24(offset);
  }

  // --- assembly ---------------------------------------------------------------------------------
  // Preamble written with room for `extraTracks` table entries; the caller must write exactly that many
  // and then the streams in the same order.
  void begin(std::uint16_t mask, std::uint16_t timebase, std::size_t extraTracks, bool writeMask) {
    mask_ = mask;
    if (writeMask) {
      byte(0xFE);
      be16(mask);
    }
    byte(0xB0);
    byte(static_cast<std::uint8_t>(timebase));
    for (std::size_t i = 0; i < extraTracks; ++i) raw({0x88, 0x00, 0x00, 0x00, 0x00});
  }
  [[nodiscard]] std::size_t track0Offset() const { return payload_.size(); }
  // The file offset the payload will start at: 0x10-byte header + 8 bytes per section + 12-byte DATA
  // chunk header. The builder always writes one section, or two when it has labels.
  [[nodiscard]] std::size_t payloadFileOffset() const { return 0x10u + 8u * (labels_.empty() ? 1u : 2u) + 12u; }
  // Patch a table entry (index 0 = the first non-zero track) once its stream offset is known.
  void patchTable(std::size_t index, std::uint8_t id, std::uint32_t offset) {
    std::size_t at = 0;
    if (payload_[0] == 0xFE) at += 3;
    at += 2;
    at += 5 * index;
    payload_[at + 1] = id;
    payload_[at + 2] = static_cast<std::uint8_t>((offset >> 16) & 0xFFu);
    payload_[at + 3] = static_cast<std::uint8_t>((offset >> 8) & 0xFFu);
    payload_[at + 4] = static_cast<std::uint8_t>(offset & 0xFFu);
  }
  void label(std::string_view name) { labels_.emplace_back(static_cast<std::uint32_t>(payload_.size()), std::string(name)); }

  [[nodiscard]] std::vector<std::uint8_t> build() const {
    std::vector<std::uint8_t> out;
    const auto put32 = [&out](std::uint32_t v) {
      out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
      out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
      out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
      out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    };
    const auto put16 = [&out](std::uint16_t v) {
      out.push_back(static_cast<std::uint8_t>(v >> 8));
      out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    };
    // LABL body first so its size is known when the section table is written.
    std::vector<std::uint8_t> labl;
    if (!labels_.empty()) {
      labl.insert(labl.end(), {'L', 'A', 'B', 'L'});
      const std::size_t sizeAt = labl.size();
      labl.resize(labl.size() + 4);
      const std::size_t countAt = labl.size();
      labl.resize(labl.size() + 4);
      const std::size_t tableStart = labl.size();
      labl.resize(labl.size() + 4 * labels_.size());
      for (std::size_t i = 0; i < labels_.size(); ++i) {
        const std::uint32_t entry = static_cast<std::uint32_t>(labl.size() - 8);  // stored: LABL + 8 + value
        labl[tableStart + 4 * i + 0] = static_cast<std::uint8_t>((entry >> 24) & 0xFFu);
        labl[tableStart + 4 * i + 1] = static_cast<std::uint8_t>((entry >> 16) & 0xFFu);
        labl[tableStart + 4 * i + 2] = static_cast<std::uint8_t>((entry >> 8) & 0xFFu);
        labl[tableStart + 4 * i + 3] = static_cast<std::uint8_t>(entry & 0xFFu);
        const std::string& name = labels_[i].second;
        const std::uint32_t streamOffset = labels_[i].first;
        for (int shift = 24; shift >= 0; shift -= 8) {
          labl.push_back(static_cast<std::uint8_t>((streamOffset >> static_cast<unsigned>(shift)) & 0xFFu));
        }
        const auto len = static_cast<std::uint32_t>(name.size());
        for (int shift = 24; shift >= 0; shift -= 8) {
          labl.push_back(static_cast<std::uint8_t>((len >> static_cast<unsigned>(shift)) & 0xFFu));
        }
        labl.insert(labl.end(), name.begin(), name.end());
        while (labl.size() % 4 != 0) labl.push_back(0);
      }
      const auto lablSize = static_cast<std::uint32_t>(labl.size());
      labl[sizeAt + 0] = static_cast<std::uint8_t>((lablSize >> 24) & 0xFFu);
      labl[sizeAt + 1] = static_cast<std::uint8_t>((lablSize >> 16) & 0xFFu);
      labl[sizeAt + 2] = static_cast<std::uint8_t>((lablSize >> 8) & 0xFFu);
      labl[sizeAt + 3] = static_cast<std::uint8_t>(lablSize & 0xFFu);
      const auto count = static_cast<std::uint32_t>(labels_.size());
      labl[countAt + 0] = static_cast<std::uint8_t>((count >> 24) & 0xFFu);
      labl[countAt + 1] = static_cast<std::uint8_t>((count >> 16) & 0xFFu);
      labl[countAt + 2] = static_cast<std::uint8_t>((count >> 8) & 0xFFu);
      labl[countAt + 3] = static_cast<std::uint8_t>(count & 0xFFu);
    }
    std::vector<std::uint8_t> data;
    data.insert(data.end(), {'D', 'A', 'T', 'A'});
    const auto dataSize = static_cast<std::uint32_t>(12 + payload_.size());
    for (int shift = 24; shift >= 0; shift -= 8) {
      data.push_back(static_cast<std::uint8_t>((dataSize >> static_cast<unsigned>(shift)) & 0xFFu));
    }
    for (int shift = 24; shift >= 0; shift -= 8) data.push_back(static_cast<std::uint8_t>((12u >> static_cast<unsigned>(shift)) & 0xFFu));
    data.insert(data.end(), payload_.begin(), payload_.end());
    out.insert(out.end(), {'R', 'S', 'E', 'Q'});
    put16(0xFEFF);
    put16(0x0100);
    const std::size_t sizeAt = out.size();
    out.resize(out.size() + 4);
    // The header is 0x10 bytes of fixed fields plus the section table, and the DATA section begins at
    // the header's end — exactly the layout the 132 extracted members have (0x20 with two sections).
    const std::uint16_t sectionCount = labl.empty() ? 1 : 2;
    const std::uint32_t dataOffset = 0x10u + 8u * sectionCount;
    put16(static_cast<std::uint16_t>(dataOffset));
    put16(sectionCount);
    put32(dataOffset);
    put32(static_cast<std::uint32_t>(data.size()));
    if (!labl.empty()) {
      put32(dataOffset + static_cast<std::uint32_t>(data.size()));
      put32(static_cast<std::uint32_t>(labl.size()));
    }
    out.insert(out.end(), data.begin(), data.end());
    out.insert(out.end(), labl.begin(), labl.end());
    const auto total = static_cast<std::uint32_t>(out.size());
    out[sizeAt + 0] = static_cast<std::uint8_t>((total >> 24) & 0xFFu);
    out[sizeAt + 1] = static_cast<std::uint8_t>((total >> 16) & 0xFFu);
    out[sizeAt + 2] = static_cast<std::uint8_t>((total >> 8) & 0xFFu);
    out[sizeAt + 3] = static_cast<std::uint8_t>(total & 0xFFu);
    return out;
  }

 private:
  std::vector<std::uint8_t> payload_;
  std::vector<std::pair<std::uint32_t, std::string>> labels_;
  std::uint16_t mask_ = 1;
};

// ---------------------------------------------------------------------------------------------------
// Synthetic checks: the container's refusals, then the stream.
// ---------------------------------------------------------------------------------------------------

void checkRefusals() {
  // Empty / short.
  {
    const std::span<const std::uint8_t> empty;
    const auto result = decodeRseq(empty);
    CHECK(!result.ok());
    CHECK(result.error.code == Code::TooSmall);
  }
  // Wrong magic.
  {
    std::vector<std::uint8_t> bytes(0x40, 0);
    std::memcpy(bytes.data(), "RSEX", 4);
    const auto result = decodeRseq(bytes);
    CHECK(!result.ok());
    CHECK(result.error.code == Code::BadSignature);
  }
  // Wrong byte-order mark.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.note(60, 100, 10);
    builder.fin();
    auto bytes = builder.build();
    bytes[4] = 0xFF;
    bytes[5] = 0x00;
    const auto result = decodeRseq(bytes);
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
    CHECK(result.error.offset == 0x04);
  }
  // A major version we do not handle.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.note(60, 100, 10);
    builder.fin();
    auto bytes = builder.build();
    bytes[6] = 0x02;
    const auto result = decodeRseq(bytes);
    CHECK(!result.ok());
    CHECK(result.error.code == Code::UnsupportedVersion);
  }
  // The declared size must equal the body size.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.note(60, 100, 10);
    builder.fin();
    auto bytes = builder.build();
    bytes[0x08] = 0x00;
    bytes[0x09] = 0x00;
    bytes[0x0A] = 0x00;
    bytes[0x0B] = 0xFF;
    const auto result = decodeRseq(bytes);
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
  }
  // A section table that does not fit the declared header.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.fin();
    auto bytes = builder.build();
    bytes[0x0F] = 0x40;  // 64 sections in a 0x20-byte header
    const auto result = decodeRseq(bytes);
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
  }
  // No DATA section: the only section is relabelled.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.fin();
    auto bytes = builder.build();
    bytes[0x18] = 'X';  // the DATA tag of a single-section member (header 0x18 + 0x10 section table)
    const auto result = decodeRseq(bytes);
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
  }
  // A DATA dataOffset below the 12-byte chunk header.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.fin();
    auto bytes = builder.build();
    const std::size_t dataOffsetAt = 0x18 + 8;  // DATA chunk header field: section start + 8
    bytes[dataOffsetAt + 0] = 0;
    bytes[dataOffsetAt + 1] = 0;
    bytes[dataOffsetAt + 2] = 0;
    bytes[dataOffsetAt + 3] = 0x04;
    const auto result = decodeRseq(bytes);
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
  }
  // A preamble whose first byte is not the timebase command.
  {
    RseqBuilder builder;
    builder.raw({0xC0, 0x40});
    const auto result = decodeRseq(builder.build());
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
  }
  // THE TIMEBASE-LESS FORM TAKES THE FORMAT DEFAULT (docs/197 §197.14): `FE mask` + track 0's stream, no 0xB0
  // and no 0x88 table. The Wii Shop Channel music is this form; its own conversion (WIPL_BGM_SHOP.mid, SMF
  // division 48, same ticks and tempo 148) and the user's ear both put our previous 96 at twice the speed.
  {
    RseqBuilder builder;
    builder.raw({0xFE, 0x00, 0x01});
    builder.note(60, 64, 48);
    builder.rest(96);
    builder.fin();
    const auto result = decodeRseq(builder.build());
    CHECK(result.ok());
    if (result.ok()) CHECK(result.value.timebase == 48);
  }
  // A mask that does not name track 0.
  {
    RseqBuilder builder;
    builder.begin(0x0002, 96, 0, true);  // mask says track 1, no table entry
    builder.fin();
    const auto result = decodeRseq(builder.build());
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
  }
  // A table entry for a track the mask does not name.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, true);
    builder.fin();
    auto bytes = builder.build();
    // Turn the single-track preamble into mask 0x0001 + one table entry for track 5.
    std::vector<std::uint8_t> patched;
    // Rebuild by hand instead of splicing: mask 0x0001, B0 96, 88 05 00 00 08, then FIN.
    RseqBuilder rebuild;
    rebuild.begin(0x0001, 96, 1, true);
    rebuild.patchTable(0, 5, 8);
    rebuild.fin();
    const auto result = decodeRseq(rebuild.build());
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
    (void)bytes;
  }
  // A mask whose popcount disagrees with the table length.
  {
    RseqBuilder rebuild;
    rebuild.begin(0x0005, 96, 1, true);  // two tracks (0 and 2) but one table entry
    rebuild.patchTable(0, 2, 8);
    rebuild.fin();
    const auto result = decodeRseq(rebuild.build());
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
  }
  // An unobserved opcode.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.raw({0xA5});
    const auto result = decodeRseq(builder.build());
    CHECK(!result.ok());
    CHECK(result.error.code == Code::UnknownOpcode);
    CHECK(result.error.detail.find("0xA5") != std::string::npos);
  }
  // A jump outside the payload.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.jump(0x7FFF);
    const auto result = decodeRseq(builder.build());
    CHECK(!result.ok());
    CHECK(result.error.code == Code::TrackOutOfRange);
  }
  // A return with an empty call stack.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.ret();
    const auto result = decodeRseq(builder.build());
    CHECK(!result.ok());
    CHECK(result.error.code == Code::TrackOutOfRange);
  }
  // Note operands running past the payload.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.byte(0x3C);
    builder.byte(0x7F);  // velocity, but no gate VLQ
    const auto result = decodeRseq(builder.build());
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
  }
  // A zero timebase is a refusal, not a silent divide-by-zero later.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 0, 0, false);
    builder.fin();
    const auto result = decodeRseq(builder.build());
    CHECK(!result.ok());
    CHECK(result.error.code == Code::CorruptHeader);
  }
  // A call that never returns is a named EventLimit (the depth guard), never a stack overflow.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.call(2);  // payload offset 2 is this very call: unbounded recursion
    RseqOptions options;
    options.maxSteps = 100000;
    const auto result = decodeRseq(builder.build(), options);
    CHECK(!result.ok());
    CHECK(result.error.code == Code::EventLimit);
  }
}

void checkStream() {
  // A single-track document: tempo, program, two notes with rests, a trailing parameter command.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.param(0xC7, 0x00);  // bank-shaped parameter
    builder.tempo(142);
    builder.program(2);
    builder.param(0xC1, 100);
    builder.rest(384);
    builder.note(51, 110, 18);
    builder.rest(24);
    builder.note(52, 127, 18);
    builder.param(0xCA, 0x05);
    builder.fin();
    const auto result = decodeRseq(builder.build());
    CHECK_MSG(result.ok(), result.ok() ? "" : result.error.detail.c_str());
    if (result.ok()) {
      const RseqSequence& sequence = *result;
      CHECK(sequence.timebase == 96);
      CHECK(sequence.trackMask == 0x0001);
      CHECK(sequence.tracks.size() == 1);
      CHECK(sequence.notes.size() == 2);
      CHECK(sequence.tempos.size() == 1);
      CHECK(sequence.programs.size() == 1);
      CHECK(!sequence.hasLoop);
      if (sequence.notes.size() == 2) {
        CHECK(sequence.notes[0].tick == 384);
        CHECK(sequence.notes[0].pitch == 51);
        CHECK(sequence.notes[0].velocity == 110);
        CHECK(sequence.notes[0].gateTicks == 18);
        CHECK(sequence.notes[0].track == 0);
        CHECK(sequence.notes[1].tick == 408);
        CHECK(sequence.notes[1].pitch == 52);
      }
      if (!sequence.tempos.empty()) {
        CHECK(sequence.tempos[0].bpm == 142);
        CHECK(sequence.tempos[0].tick == 0);
      }
      if (!sequence.programs.empty()) {
        CHECK(sequence.programs[0].program == 2);
      }
      // The parameter family is named as not projected, with its corpus count for this document.
      CHECK(!sequence.notProjected.empty());
      bool sawC7 = false;
      bool sawCA = false;
      for (const auto& entry : sequence.notProjected) {
        if (entry.opcode == 0xC7) sawC7 = entry.count == 1;
        if (entry.opcode == 0xCA) sawCA = entry.count == 1;
      }
      CHECK(sawC7);
      CHECK(sawCA);
      CHECK(sequence.opcodeCounts[0xE1] == 1);
      CHECK(sequence.tracks[0].noteCount == 2);
      // Commands are recorded verbatim and never include notes or rests (they have their own lists).
      for (const auto& command : sequence.commands) {
        CHECK(command.opcode >= 0x80);
        CHECK(command.opcode != 0x80);
      }
    }
  }
  // A note does not advance the clock; a rest does. Three notes back to back are all on the same tick.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.note(60, 64, 48);
    builder.note(62, 64, 48);
    builder.note(64, 64, 48);
    builder.rest(96);
    builder.note(65, 64, 48);
    builder.fin();
    const auto result = decodeRseq(builder.build());
    CHECK(result.ok());
    if (result.ok()) {
      const auto& notes = result->notes;
      CHECK(notes.size() == 4);
      if (notes.size() == 4) {
        CHECK(notes[0].tick == 0);
        CHECK(notes[1].tick == 0);
        CHECK(notes[2].tick == 0);
        CHECK(notes[3].tick == 96);
      }
    }
  }
  // Call and return: the subroutine's notes land once per call, at the call's tick.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    const std::size_t body = builder.track0Offset();
    builder.program(3);
    builder.rest(24);
    const std::size_t callAt = builder.track0Offset();
    builder.call(0);        // patched below to the subroutine offset
    builder.rest(24);
    const std::size_t callAt2 = builder.track0Offset();
    builder.call(0);        // patched below
    builder.fin();
    const std::size_t sub = builder.track0Offset();
    builder.note(60, 100, 12);
    builder.ret();
    auto bytes = builder.build();
    // Patch both call operands to `sub` (payload-relative). The payload begins after the header and the
    // DATA chunk header, which the builder knows.
    const std::size_t payload = builder.payloadFileOffset();
    for (const std::size_t callOffset : {callAt, callAt2}) {
      const std::size_t at = payload + callOffset + 1u;
      bytes[at + 0] = static_cast<std::uint8_t>((sub >> 16) & 0xFFu);
      bytes[at + 1] = static_cast<std::uint8_t>((sub >> 8) & 0xFFu);
      bytes[at + 2] = static_cast<std::uint8_t>(sub & 0xFFu);
    }
    const auto result = decodeRseq(bytes);
    CHECK_MSG(result.ok(), result.ok() ? "" : result.error.detail.c_str());
    if (result.ok()) {
      const auto& notes = result->notes;
      CHECK(notes.size() == 2);
      if (notes.size() == 2) {
        CHECK(notes[0].tick == 24);
        CHECK(notes[1].tick == 48);
      }
      CHECK(result->opcodeCounts[0x8A] == 2);
      CHECK(result->opcodeCounts[0xFD] == 2);
      (void)body;
    }
  }
  // A back-edge is the loop; the loop start tick is the tick the target was first executed at.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    const std::size_t setup = builder.track0Offset();
    builder.param(0xC7, 0x00);
    const std::size_t loopStart = builder.track0Offset();
    builder.note(60, 100, 24);
    builder.rest(24);
    builder.note(62, 100, 24);
    builder.rest(24);
    builder.jump(static_cast<std::uint32_t>(loopStart));
    builder.fin();
    const auto result = decodeRseq(builder.build());
    CHECK(result.ok());
    if (result.ok()) {
      const RseqSequence& sequence = *result;
      CHECK(sequence.hasLoop);
      CHECK(sequence.loopStartOffset == loopStart);
      CHECK(sequence.loopStartTick == 0);
      CHECK(sequence.loopEndTick == 48);
      CHECK(sequence.loopStartOffset > setup);
      CHECK(sequence.notes.size() == 2);
      CHECK(sequence.tracks.size() == 1);
      CHECK(sequence.tracks[0].looped);
      CHECK(sequence.tracks[0].endTick == 48);
    }
  }
  // Two tracks opened from the preamble; both start at tick 0.
  {
    RseqBuilder builder;
    builder.begin(0x0003, 96, 1, true);
    const std::size_t track0 = builder.track0Offset();
    builder.note(60, 100, 24);
    builder.fin();
    const std::size_t track1 = builder.track0Offset();
    builder.rest(24);
    builder.note(72, 90, 24);
    builder.fin();
    builder.patchTable(0, 1, static_cast<std::uint32_t>(track1));
    const auto result = decodeRseq(builder.build());
    CHECK_MSG(result.ok(), result.ok() ? "" : result.error.detail.c_str());
    if (result.ok()) {
      const RseqSequence& sequence = *result;
      CHECK(sequence.trackMask == 0x0003);
      CHECK(sequence.tracks.size() == 2);
      CHECK(sequence.notes.size() == 2);
      CHECK(sequence.tracks[0].start == track0);
      CHECK(sequence.tracks[1].start == track1);
      if (sequence.notes.size() == 2) {
        CHECK(sequence.notes[0].track == 0);
        CHECK(sequence.notes[0].tick == 0);
        CHECK(sequence.notes[1].track == 1);
        CHECK(sequence.notes[1].tick == 24);
        CHECK(sequence.notes[1].pitch == 72);
      }
    }
  }
  // Labels: payload-relative offsets and names come back verbatim.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    const std::size_t trackStart = builder.track0Offset();
    builder.label("SMF_TEST_Track_0");
    const std::size_t loopStart = builder.track0Offset();
    builder.label("SMF_TEST_Track_0_LoopStart");
    builder.note(60, 100, 24);
    builder.jump(static_cast<std::uint32_t>(loopStart));
    const auto result = decodeRseq(builder.build());
    CHECK_MSG(result.ok(), result.ok() ? "" : result.error.detail.c_str());
    if (result.ok()) {
      CHECK(result->labels.size() == 2);
      if (result->labels.size() == 2) {
        CHECK(result->labels[0].offset == trackStart);
        CHECK(result->labels[0].name == "SMF_TEST_Track_0");
        CHECK(result->labels[1].offset == loopStart);
        CHECK(result->labels[1].name == "SMF_TEST_Track_0_LoopStart");
      }
      CHECK(result->hasLoop);
      CHECK(result->loopStartTick == 0);
    }
  }
  // Determinism: the same bytes decode to the same events twice.
  {
    RseqBuilder builder;
    builder.begin(0x0001, 96, 0, false);
    builder.tempo(150);
    builder.program(8);
    for (int i = 0; i < 16; ++i) {
      builder.note(static_cast<std::uint8_t>(48 + (i % 12)), 100, 12);
      builder.rest(12);
    }
    builder.fin();
    const auto bytes = builder.build();
    const auto first = decodeRseq(bytes);
    const auto second = decodeRseq(bytes);
    CHECK(first.ok() && second.ok());
    if (first.ok() && second.ok()) {
      CHECK(first->notes.size() == second->notes.size());
      CHECK(first->tempos.size() == second->tempos.size());
      CHECK(first->programs.size() == second->programs.size());
      bool same = first->notes.size() == second->notes.size();
      for (std::size_t i = 0; same && i < first->notes.size(); ++i) {
        same = first->notes[i].tick == second->notes[i].tick && first->notes[i].pitch == second->notes[i].pitch &&
               first->notes[i].velocity == second->notes[i].velocity && first->notes[i].gateTicks == second->notes[i].gateTicks;
      }
      CHECK(same);
    }
  }
  // The public opcode table: widths agree with the measured layout and names are stable.
  {
    CHECK(operandCount(0x81) == 1);
    CHECK(operandCount(0x88) == 4);
    CHECK(operandCount(0x89) == 3);
    CHECK(operandCount(0x8A) == 3);
    CHECK(operandCount(0xB0) == 1);
    CHECK(operandCount(0xE1) == 2);
    CHECK(operandCount(0xC6) == 1);
    CHECK(operandCount(0xD0) == 1);
    CHECK(operandCount(0xD1) == 1);
    CHECK(operandCount(0xD2) == 1);
    CHECK(operandCount(0xD3) == 1);
    CHECK(operandCount(0xA1) == 0);
    CHECK(operandCount(0xF0) == 4);
    CHECK(operandCount(0xFC) == 0);
    CHECK(opcodeName(0xD0) == "attack");
    CHECK(opcodeName(0xF0) == "extended");
    CHECK(operandCount(0xFD) == 0);
    CHECK(operandCount(0xFF) == 0);
    CHECK(operandCount(0x80) == 0xFE);
    CHECK(operandCount(0x3C) == 0xFE);
    CHECK(operandCount(0xA5) == 0xFF);
    CHECK(opcodeName(0x3C) == "note");
    CHECK(opcodeName(0x80) == "rest");
    CHECK(opcodeName(0x89) == "jump");
    CHECK(opcodeName(0xE1) == "tempo");
    CHECK(opcodeName(0xA5) == "unknown");
  }
}

// ---------------------------------------------------------------------------------------------------
// The MIDI oracle: a self-contained SMF reader (format 0/1, running status, VLQ, tempo, program).
// ---------------------------------------------------------------------------------------------------

struct SmfNote {
  std::uint32_t tick = 0;
  std::uint8_t pitch = 0;
  std::uint8_t velocity = 0;
  std::uint32_t gate = 0;
  std::uint8_t channel = 0;
};

struct Smf {
  std::uint16_t ppqn = 0;
  std::size_t trackCount = 0;
  std::vector<SmfNote> notes;  // sorted by (tick, pitch)
  std::vector<std::uint32_t> tempos;  // microseconds per quarter note, in event order
  std::vector<std::uint8_t> programs;
};

[[nodiscard]] bool readVlq(const std::vector<std::uint8_t>& bytes, std::size_t& at, std::uint32_t& value) {
  value = 0;
  for (int i = 0; i < 5; ++i) {
    if (at >= bytes.size()) return false;
    const std::uint8_t byte = bytes[at++];
    value = (value << 7) | (byte & 0x7Fu);
    if ((byte & 0x80u) == 0) return true;
  }
  return false;
}

[[nodiscard]] std::uint32_t readBe32(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  return (static_cast<std::uint32_t>(bytes[at]) << 24) | (static_cast<std::uint32_t>(bytes[at + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 8) | static_cast<std::uint32_t>(bytes[at + 3]);
}

[[nodiscard]] std::uint16_t readBe16(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[at]) << 8) | bytes[at + 1]);
}

// Decode one MTrk body: note-ons are paired with the next note-off on (channel, pitch) FIFO-wise.
void decodeTrack(const std::vector<std::uint8_t>& body, Smf& smf) {
  std::size_t at = 0;
  std::uint32_t tick = 0;
  int running = -1;
  std::map<std::pair<std::uint8_t, std::uint8_t>, std::vector<std::pair<std::uint32_t, std::uint8_t>>> pending;
  while (at < body.size()) {
    std::uint32_t delta = 0;
    if (!readVlq(body, at, delta)) return;
    tick += delta;
    if (at >= body.size()) return;
    std::uint8_t status = body[at];
    if (status < 0x80) {
      if (running < 0) return;
      status = static_cast<std::uint8_t>(running);
    } else {
      ++at;
    }
    if (status == 0xFF) {
      if (at >= body.size()) return;
      const std::uint8_t meta = body[at++];
      std::uint32_t length = 0;
      if (!readVlq(body, at, length)) return;
      if (meta == 0x51 && length == 3 && at + 3 <= body.size()) {
        smf.tempos.push_back((static_cast<std::uint32_t>(body[at]) << 16) | (static_cast<std::uint32_t>(body[at + 1]) << 8) |
                             body[at + 2]);
      }
      if (meta == 0x2F) return;
      at += length;
      continue;
    }
    if (status == 0xF0 || status == 0xF7) {
      std::uint32_t length = 0;
      if (!readVlq(body, at, length)) return;
      at += length;
      continue;
    }
    const std::uint8_t kind = status & 0xF0u;
    const auto channel = static_cast<std::uint8_t>(status & 0x0Fu);
    if (kind == 0x90 || kind == 0x80) {
      if (at + 2 > body.size()) return;
      const std::uint8_t pitch = body[at];
      const std::uint8_t velocity = body[at + 1];
      at += 2;
      running = status;
      const auto key = std::make_pair(channel, pitch);
      if (kind == 0x90 && velocity > 0) {
        pending[key].emplace_back(tick, velocity);
      } else if (auto it = pending.find(key); it != pending.end() && !it->second.empty()) {
        const auto [onTick, onVelocity] = it->second.front();
        it->second.erase(it->second.begin());
        smf.notes.push_back(SmfNote{.tick = onTick,
                                    .pitch = pitch,
                                    .velocity = onVelocity,
                                    .gate = tick - onTick,
                                    .channel = channel});
      }
      continue;
    }
    if (kind == 0xC0) {
      if (at + 1 > body.size()) return;
      smf.programs.push_back(body[at]);
      at += 1;
      running = status;
      continue;
    }
    if (kind == 0xA0 || kind == 0xB0 || kind == 0xE0) {
      at += 2;
      running = status;
      continue;
    }
    if (kind == 0xD0) {
      at += 1;
      running = status;
      continue;
    }
    return;  // unknown status: stop this track rather than read past it
  }
}

[[nodiscard]] bool loadSmf(const std::filesystem::path& path, Smf& smf) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  if (bytes.size() < 14 || std::memcmp(bytes.data(), "MThd", 4) != 0) return false;
  const std::uint32_t headerLength = readBe32(bytes, 4);
  if (headerLength < 6 || 8u + headerLength > bytes.size()) return false;
  const std::uint16_t division = readBe16(bytes, 12);
  if ((division & 0x8000u) != 0) return false;  // SMPTE timecode: not used by this corpus
  smf.ppqn = division;
  std::size_t at = 8u + headerLength;
  while (at + 8 <= bytes.size()) {
    if (std::memcmp(bytes.data() + at, "MTrk", 4) != 0) break;
    const std::uint32_t length = readBe32(bytes, at + 4);
    if (at + 8u + length > bytes.size()) return false;
    const std::vector<std::uint8_t> body(bytes.begin() + static_cast<std::ptrdiff_t>(at + 8),
                                         bytes.begin() + static_cast<std::ptrdiff_t>(at + 8 + length));
    decodeTrack(body, smf);
    ++smf.trackCount;
    at += 8u + length;
  }
  std::sort(smf.notes.begin(), smf.notes.end(), [](const SmfNote& a, const SmfNote& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    if (a.pitch != b.pitch) return a.pitch < b.pitch;
    return a.velocity < b.velocity;
  });
  return true;
}

// ---------------------------------------------------------------------------------------------------
// The oracle comparison.
// ---------------------------------------------------------------------------------------------------

struct SongResult {
  std::string name;
  std::size_t rseqNotes = 0;
  std::size_t midiNotes = 0;
  std::size_t exact = 0;
  std::size_t content = 0;  // (pitch, velocity, gate) without the tick
  std::size_t rseqTracks = 0;
  std::size_t midiTracks = 0;
  std::uint16_t rseqTimebase = 0;
  std::uint16_t midiPpqn = 0;
  std::int64_t rseqTempo = -1;
  std::int64_t midiTempo = -1;  // BPM, rounded
  std::uint64_t rseqFirstTick = 0;
  std::uint64_t midiFirstTick = 0;
  bool hasLoop = false;
  std::uint32_t loopStartOffset = 0;
  std::uint64_t loopStartTick = 0;
  std::uint64_t loopEndTick = 0;
};

[[nodiscard]] std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

[[nodiscard]] std::string compactHistogram(const std::map<int, int>& histogram) {
  std::string out;
  for (const auto& [pitch, count] : histogram) {
    if (!out.empty()) out.push_back(' ');
    out += std::to_string(pitch);
    out.push_back(':');
    out += std::to_string(count);
  }
  return out;
}

[[nodiscard]] bool runOracle() {
  const char* brsarEnv = std::getenv("AKSEQ_MM9_BRSAR_DIR");
  const char* midiEnv = std::getenv("AKSEQ_MM9_MIDI_DIR");
  const std::filesystem::path brsarDir = brsarEnv != nullptr ? brsarEnv : "scratch/mm9/brsar";
  const std::filesystem::path midiDir = midiEnv != nullptr ? midiEnv : "I:\\music work\\mm9_sequences";
  if (!std::filesystem::is_directory(brsarDir)) {
    std::printf("SKIP: RSEQ fixtures not found at %s (set AKSEQ_MM9_BRSAR_DIR)\n", brsarDir.string().c_str());
    return false;
  }
  if (!std::filesystem::is_directory(midiDir)) {
    std::printf("SKIP: MIDI oracle not found at %s (set AKSEQ_MM9_MIDI_DIR)\n", midiDir.string().c_str());
    return false;
  }
  std::vector<std::filesystem::path> members;
  for (const auto& entry : std::filesystem::directory_iterator(brsarDir)) {
    if (!entry.is_regular_file()) continue;
    if (entry.path().extension() == ".rseq") members.push_back(entry.path());
  }
  std::sort(members.begin(), members.end());
  if (members.empty()) {
    std::printf("SKIP: no *.rseq members under %s\n", brsarDir.string().c_str());
    return false;
  }

  std::vector<SongResult> results;
  std::size_t totalNotes = 0;
  std::size_t totalExact = 0;
  std::size_t totalContent = 0;
  std::size_t totalMidi = 0;
  std::size_t identicalSongs = 0;
  std::size_t songsWithMidi = 0;
  std::size_t ppqnMatches = 0;
  std::size_t tempoMatches = 0;
  std::size_t songsWithTempo = 0;
  std::size_t decodeFailures = 0;
  std::size_t loopLabels = 0;
  std::size_t loopLabelsMatched = 0;

  std::printf("\n== RSEQ vs MIDI oracle ==\n");
  std::printf("%-24s %5s %5s %5s %5s %-13s %-11s %-9s %s\n", "song", "rseq", "midi", "exact", "cont", "tracks r/m",
              "tempo r/m", "first r/m", "verdict");
  for (const auto& member : members) {
    const std::string name = member.stem().string();
    const auto bytes = readFile(member);
    const auto decoded = decodeRseq(bytes);
    if (!decoded.ok()) {
      ++decodeFailures;
      std::printf("%-24s DECODE FAILED code=%s offset=%llu detail=%s\n", name.c_str(),
                  akseq::base::codeName(decoded.error.code),
                  static_cast<unsigned long long>(decoded.error.offset), decoded.error.detail.c_str());
      continue;
    }
    const RseqSequence& sequence = *decoded;
    totalNotes += sequence.notes.size();
    // Structural corroboration of the loop model: every LABL `*_LoopStart` label offset must be the
    // operand of some 0x89 jump in the same document (264/264 in the corpus).
    {
      std::vector<std::uint32_t> jumpTargets;
      for (const auto& command : sequence.commands) {
        if (command.opcode != 0x89 || command.operandCount < 3) continue;
        jumpTargets.push_back((static_cast<std::uint32_t>(command.operands[0]) << 16) |
                              (static_cast<std::uint32_t>(command.operands[1]) << 8) |
                              static_cast<std::uint32_t>(command.operands[2]));
      }
      for (const auto& label : sequence.labels) {
        static constexpr std::string_view kSuffix = "_LoopStart";
        if (label.name.size() < kSuffix.size()) continue;
        if (label.name.compare(label.name.size() - kSuffix.size(), kSuffix.size(), kSuffix) != 0) continue;
        ++loopLabels;
        if (std::find(jumpTargets.begin(), jumpTargets.end(), label.offset) != jumpTargets.end()) ++loopLabelsMatched;
      }
    }
    SongResult result;
    result.name = name;
    result.rseqNotes = sequence.notes.size();
    result.rseqTracks = sequence.tracks.size();
    result.rseqTimebase = sequence.timebase;
    result.hasLoop = sequence.hasLoop;
    result.loopStartOffset = sequence.loopStartOffset;
    result.loopStartTick = sequence.loopStartTick;
    result.loopEndTick = sequence.loopEndTick;
    if (!sequence.notes.empty()) result.rseqFirstTick = sequence.notes.front().tick;
    if (!sequence.tempos.empty()) result.rseqTempo = sequence.tempos.front().bpm;

    const std::filesystem::path midiPath = midiDir / (name + ".mid");
    if (!std::filesystem::is_regular_file(midiPath)) {
      results.push_back(result);
      std::printf("%-24s %5zu %5s %5s %5s %-13s %-11s %-9s %s\n", name.c_str(), result.rseqNotes, "-", "-", "-", "-",
                  "-", "-", "(no midi)");
      continue;
    }
    Smf smf;
    if (!loadSmf(midiPath, smf)) {
      results.push_back(result);
      std::printf("%-24s %5zu %5s %5s %5s %-13s %-11s %-9s %s\n", name.c_str(), result.rseqNotes, "-", "-", "-", "-",
                  "-", "-", "(midi unreadable)");
      continue;
    }
    ++songsWithMidi;
    result.midiNotes = smf.notes.size();
    result.midiTracks = smf.trackCount;
    result.midiPpqn = smf.ppqn;
    if (!smf.notes.empty()) result.midiFirstTick = smf.notes.front().tick;
    if (!smf.tempos.empty() && smf.tempos.front() != 0) {
      result.midiTempo = static_cast<std::int64_t>((60'000'000.0 / static_cast<double>(smf.tempos.front())) + 0.5);
    }
    totalMidi += smf.notes.size();
    if (result.rseqTimebase == result.midiPpqn) ++ppqnMatches;
    ++songsWithTempo;
    if (result.rseqTempo >= 0 && result.midiTempo >= 0 && result.rseqTempo == result.midiTempo) ++tempoMatches;

    // Multiset comparison on (tick, pitch, velocity, gate), then on (pitch, velocity, gate).
    std::map<std::array<std::uint32_t, 4>, int> midiExact;
    std::map<std::array<std::uint32_t, 3>, int> midiContent;
    for (const SmfNote& note : smf.notes) {
      midiExact[{note.tick, note.pitch, note.velocity, note.gate}] += 1;
      midiContent[{note.pitch, note.velocity, note.gate}] += 1;
    }
    for (const auto& note : sequence.notes) {
      const std::array<std::uint32_t, 4> key{note.tick, note.pitch, note.velocity, note.gateTicks};
      if (auto it = midiExact.find(key); it != midiExact.end() && it->second > 0) {
        --it->second;
        ++result.exact;
      }
      const std::array<std::uint32_t, 3> contentKey{note.pitch, note.velocity, note.gateTicks};
      if (auto it = midiContent.find(contentKey); it != midiContent.end() && it->second > 0) {
        --it->second;
        ++result.content;
      }
    }
    totalExact += result.exact;
    totalContent += result.content;
    if (result.exact == result.rseqNotes && result.rseqNotes == result.midiNotes) ++identicalSongs;
    results.push_back(result);
    const bool same = result.exact == result.rseqNotes && result.rseqNotes == result.midiNotes;
    std::printf("%-24s %5zu %5zu %5zu %5zu %2zu/%-10zu %3lld/%-7lld %5llu/%-5llu %s\n", name.c_str(),
                result.rseqNotes, result.midiNotes, result.exact, result.content, result.rseqTracks, result.midiTracks,
                static_cast<long long>(result.rseqTempo), static_cast<long long>(result.midiTempo),
                static_cast<unsigned long long>(result.rseqFirstTick),
                static_cast<unsigned long long>(result.midiFirstTick), same ? "identical" : "DIFF");
  }

  // Pitch histograms, per song, for the songs that are not identical (the ones that need an explanation).
  std::printf("\n== pitch histograms (rseq) for the non-identical songs ==\n");
  for (const auto& member : members) {
    const std::string name = member.stem().string();
    const auto bytes = readFile(member);
    const auto decoded = decodeRseq(bytes);
    if (!decoded.ok()) continue;
    std::map<int, int> histogram;
    for (const auto& note : decoded->notes) ++histogram[note.pitch];
    const bool identical = [&]() {
      for (const SongResult& result : results) {
        if (result.name == name) return result.exact == result.rseqNotes && result.rseqNotes == result.midiNotes;
      }
      return false;
    }();
    if (identical) continue;
    std::printf("  %-22s notes=%4zu hist=%s\n", name.c_str(), decoded->notes.size(),
                compactHistogram(histogram).c_str());
  }

  std::printf("\n== totals ==\n");
  std::printf("  members=%zu withMidi=%zu decodeFailures=%zu\n", members.size(), songsWithMidi, decodeFailures);
  std::printf("  rseq notes=%zu  midi notes=%zu  exact=%zu  content=%zu\n", totalNotes, totalMidi, totalExact,
              totalContent);
  std::printf("  note-set identical songs=%zu/%zu\n", identicalSongs, songsWithMidi);
  std::printf("  ppqn == timebase: %zu/%zu   tempo equal: %zu/%zu\n", ppqnMatches, songsWithMidi, tempoMatches,
              songsWithTempo);
  std::printf("  LABL *_LoopStart labels that are a jump operand: %zu/%zu\n", loopLabelsMatched, loopLabels);

  // --- assertions ---------------------------------------------------------------------------------
  // RSEQ-side facts are pinned: they depend only on the extracted members.
  CHECK_MSG(decodeFailures == 0, "every extracted member must decode");
  CHECK_MSG(members.size() == 132, "132 RSEQ members are extracted from rockman9.brsar");
  CHECK_MSG(totalNotes == 35045, "note census over the 132 extracted members changed");
  CHECK_MSG(identicalSongs == 100, "note-set-identical song count changed");
  CHECK_MSG(totalExact == 33071, "exact (tick, pitch, velocity, gate) match count changed");
  CHECK_MSG(totalContent == 33307, "content (pitch, velocity, gate) match count changed");
  CHECK_MSG(totalMidi > totalNotes, "the oracle carries more notes than the game sequences");
  CHECK_MSG(ppqnMatches == songsWithMidi, "the timebase must equal the SMF PPQN for every song");
  CHECK_MSG(tempoMatches + 1 >= songsWithTempo, "at most one song may differ in tempo (SEQ_SPLASHWOMAN_S1)");
  CHECK_MSG(loopLabels == 264 && loopLabelsMatched == loopLabels,
            "every LABL *_LoopStart label must be the operand of a 0x89 jump");
  // The simple song the increment started from, pinned by name.
  for (const SongResult& result : results) {
    if (result.name == "SEQ_SE_OUT_NO") {
      CHECK(result.rseqNotes == 1);
      CHECK(result.midiNotes == 1);
      CHECK(result.exact == 1);
    }
    if (result.name == "SEQ_STAGESELECT_S1") {
      CHECK(result.rseqNotes == 117);
      CHECK(result.midiNotes == 117);
      CHECK(result.exact == 117);
      CHECK(result.rseqTracks == 2);
      CHECK(result.rseqTimebase == 96);
      CHECK(result.rseqTempo == 142);
      CHECK(result.rseqFirstTick == 384);
      // The SMF's first note is the one-note padding track at tick 0; its melodic line starts at 384,
      // which is where the RSEQ's first note lands (after its 0x80 384 rest).
      CHECK(result.midiFirstTick == 0);
      // The LABL `SMF_RM9033_S1_Track_0_LoopStart` label is payload offset 0x1C, which is the first
      // note and the jump's target; the back-edge runs at tick 6528.
      CHECK(result.loopStartOffset == 0x1C);
      CHECK(result.loopStartTick == 384);
      CHECK(result.loopEndTick == 6528);
      CHECK(result.hasLoop);
    }
    if (result.name == "SEQ_STAGESELECT_S2") CHECK(result.rseqNotes == 187 && result.exact == 187);
    if (result.name == "SEQ_STAGESELECT_TR") CHECK(result.rseqNotes == 159 && result.exact == 159);
    if (result.name == "SEQ_STAGESELECT_NO") CHECK(result.rseqNotes == 199 && result.exact == 199);
  }
  return true;
}

// Every truncation of a valid document must come back as a named error, never a crash and never a
// sequence that claims to be complete.
void checkRobustness() {
  RseqBuilder builder;
  builder.begin(0x0003, 96, 1, true);
  builder.tempo(150);
  builder.program(4);
  builder.rest(48);
  builder.note(60, 100, 24);
  builder.call(0);  // patched below
  builder.fin();
  const std::size_t sub = builder.track0Offset();
  builder.note(64, 90, 12);
  builder.ret();
  builder.patchTable(0, 1, static_cast<std::uint32_t>(builder.track0Offset()));
  builder.note(72, 80, 24);
  builder.fin();
  auto bytes = builder.build();
  const std::size_t payload = builder.payloadFileOffset();
  // Patch the call operand: it sits 21 bytes into the payload (track mask 3, timebase 2, table 5,
  // tempo 3, program 2, rest 2, note 3, then the call opcode and its three operand bytes).
  const std::size_t callOperand = payload + 3u + 2u + 5u + 3u + 2u + 2u + 3u + 1u;
  bytes[callOperand + 0] = static_cast<std::uint8_t>((sub >> 16) & 0xFFu);
  bytes[callOperand + 1] = static_cast<std::uint8_t>((sub >> 8) & 0xFFu);
  bytes[callOperand + 2] = static_cast<std::uint8_t>(sub & 0xFFu);
  const auto full = decodeRseq(bytes);
  CHECK_MSG(full.ok(), full.ok() ? "" : full.error.detail.c_str());
  if (full.ok()) {
    CHECK(full->notes.size() == 3);  // track 0: 60 and 64 (from the call), track 1: 72
    CHECK(full->tracks.size() == 2);
  }
  for (std::size_t length = 0; length < bytes.size(); length += 3) {
    const std::span<const std::uint8_t> truncated(bytes.data(), length);
    const auto result = decodeRseq(truncated);
    ++gChecks;
    if (result.ok()) {
      ++gFailures;
      std::printf("FAIL truncation at %zu decoded as a complete sequence\n", length);
    }
  }
}

}  // namespace

int main() {
  std::printf("== synthetic RSEQ checks ==\n");
  checkRefusals();
  checkStream();
  checkRobustness();
  if (gFailures == 0) {
    std::printf("synthetic: %d checks passed\n", gChecks);
  } else {
    std::printf("synthetic: %d of %d checks FAILED\n", gFailures, gChecks);
    return 1;
  }
  if (!runOracle()) return 3;  // SKIP: fixtures absent
  if (gFailures != 0) {
    std::printf("oracle: %d of %d checks FAILED\n", gFailures, gChecks);
    return 1;
  }
  std::printf("oracle: %d checks passed\n", gChecks);
  return 0;
}
