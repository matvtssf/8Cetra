// Akao Sequencer — N64 Zelda64 AudioTables + Audiobank soundfont parser tests (N2c).
//
// Synthetic only: every fixture is built in-test from hand-written bytes, so CI runs on a clone with no game
// data and the assertions state the byte offsets they pin (AGENTS §5). What each deliberate break would do:
//   * an AudioTable entry that trusts a wrong header offset fails the table-count/pad checks (the "off by
//     one" case below is the exact one the locator could hit);
//   * a soundfont parser that forgot the pointer-vs-offset law (drums/SFX/instruments have three different
//     list forms) fails the three list checks and the parsed-record offsets;
//   * a book parser that ignored the 8-byte tail padding over-reads the next record (the refusal case);
//   * a sample-span resolver that guessed a codec length passes the 4-bit/2-bit cases but fails the
//     CODEC_REVERB/unknown-codec named refusals;
//   * a two-bank resolver that assumed bank 1 fails the medium=1 sample.
//
// The optional manual probe (env var AKSEQ_N64_SOUNDFONT_PROBE=<dir>) is NOT part of CI: it reads the
// gitignored extracted OoT segments the census produced and checks the parsed counts against docs/170 §8.
// No game bytes are committed and CI never sets the variable; the probe prints [M] lines when it runs.

#include "akseq/codec/n64/n64_soundfont.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::n64::AudioTableAddresses;
using akseq::codec::n64::AudioTables;
using akseq::codec::n64::SampleCodec;
using akseq::codec::n64::Soundfont;
using akseq::codec::n64::SoundfontDescriptor;
using akseq::codec::n64::SoundfontSample;

int gFailures = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    std::printf("FAIL %s\n", what.c_str());
    ++gFailures;
  }
}

// ---- little helpers over a mutable byte vector -------------------------------------------------

void putU16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value >> 8);
  bytes[offset + 1] = static_cast<std::uint8_t>(value & 0xFFu);
}

void putU32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value >> 24);
  bytes[offset + 1] = static_cast<std::uint8_t>(value >> 16);
  bytes[offset + 2] = static_cast<std::uint8_t>(value >> 8);
  bytes[offset + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}

void putF32(std::vector<std::uint8_t>& bytes, std::size_t offset, float value) {
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  putU32(bytes, offset, bits);
}

void putS16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::int16_t value) {
  putU16(bytes, offset, static_cast<std::uint16_t>(value));
}

// One AudioTableEntry as the ROM stores it (docs/166 §3.1).
void putAudioTableEntry(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t romAddr,
                        std::uint32_t size, std::int8_t medium, std::int8_t cachePolicy,
                        std::int16_t shortData1, std::int16_t shortData2, std::int16_t shortData3) {
  putU32(bytes, offset, romAddr);
  putU32(bytes, offset + 4, size);
  bytes[offset + 8] = static_cast<std::uint8_t>(medium);
  bytes[offset + 9] = static_cast<std::uint8_t>(cachePolicy);
  putS16(bytes, offset + 10, shortData1);
  putS16(bytes, offset + 12, shortData2);
  putS16(bytes, offset + 14, shortData3);
}

void putAudioTableHeader(std::vector<std::uint8_t>& bytes, std::size_t offset, std::int16_t count) {
  putU16(bytes, offset, static_cast<std::uint16_t>(count));
  putU16(bytes, offset + 2, 0);  // unkMediumParam
  putU32(bytes, offset + 4, 0);  // header romAddr: 0 in every measured OoT table (docs/166 §3.5)
  for (std::size_t i = 8; i < 16; ++i) {
    bytes[offset + i] = 0;
  }
}

// ---- fixture A: the four descriptor tables in a synthetic code segment -------------------------

constexpr std::size_t kSfTable = 0x40;
constexpr std::size_t kFontTable = 0x80;
constexpr std::size_t kSeqTable = 0xA0;
constexpr std::size_t kSbTable = 0x120;
constexpr std::size_t kCodeBytes = 0x180;

std::vector<std::uint8_t> makeCodeSegment() {
  std::vector<std::uint8_t> code(kCodeBytes, 0);

  putAudioTableHeader(code, kSfTable, 2);
  putAudioTableEntry(code, kSfTable + 0x10, 0x0100, 0x0020, 2, 0, 0x00FF, 0x0201, 3);
  putAudioTableEntry(code, kSfTable + 0x20, 0x0120, 0x0010, 2, 1, 0x01FF, 0x0500, 0);

  // gSequenceFontTable: 3 u16 offsets then the lists (docs/166 §3.4). Derived length = seq - font = 0x20.
  putU16(code, kFontTable + 0, 0x0006);
  putU16(code, kFontTable + 2, 0x000A);
  putU16(code, kFontTable + 4, 0x000E);
  code[kFontTable + 6] = 2;  // seq 0: numFonts
  code[kFontTable + 7] = 1;
  code[kFontTable + 8] = 0;
  code[kFontTable + 0x0A] = 1;  // seq 1: numFonts
  code[kFontTable + 0x0B] = 1;
  code[kFontTable + 0x0E] = 0;  // seq 2: empty list

  putAudioTableHeader(code, kSeqTable, 3);
  putAudioTableEntry(code, kSeqTable + 0x10, 0x0000, 0x0100, 2, 2, 0, 0, 0);
  putAudioTableEntry(code, kSeqTable + 0x20, 0x0100, 0x0080, 2, 2, 0, 0, 0);
  putAudioTableEntry(code, kSeqTable + 0x30, 1, 0, 2, 2, 0, 0, 0);  // pointer to entry 1

  putAudioTableHeader(code, kSbTable, 2);
  putAudioTableEntry(code, kSbTable + 0x10, 0x0000, 0x0200, 2, 4, 0, 0, 0);
  putAudioTableEntry(code, kSbTable + 0x20, 0, 0, 2, 4, 0, 0, 0);  // pointer to entry 0
  return code;
}

AudioTableAddresses makeAddresses() {
  AudioTableAddresses addresses;
  addresses.soundFontTable = static_cast<std::uint32_t>(kSfTable);
  addresses.sequenceFontTable = static_cast<std::uint32_t>(kFontTable);
  addresses.sequenceTable = static_cast<std::uint32_t>(kSeqTable);
  addresses.sampleBankTable = static_cast<std::uint32_t>(kSbTable);
  addresses.sequenceFontTableLength = 0;  // derive it (docs/166 §3.1)
  return addresses;
}

// ---- fixture B: one soundfont file (docs/166 §7.2) ---------------------------------------------

constexpr std::size_t kDrumList = 0x40;
constexpr std::size_t kSfxList = 0x50;
constexpr std::size_t kInstr0 = 0x70;
constexpr std::size_t kInstr1 = 0x90;
constexpr std::size_t kDrum0 = 0xB0;
constexpr std::size_t kDrum1 = 0xC0;
constexpr std::size_t kSampleA = 0xD0;
constexpr std::size_t kSampleB = 0xE0;
constexpr std::size_t kLoop = 0x100;
constexpr std::size_t kEnvelope0 = 0x150;
constexpr std::size_t kEnvelope1 = 0x160;
constexpr std::size_t kBook = 0x1B0;
constexpr std::size_t kSoundfontBytes = 0x1E0;

const std::array<std::int16_t, 16> kBookCoefficients = {100, -50, 25, 12, -6, 3, -2, 1,
                                                        7,   -7,  14, -14, 21, -21, 28, -28};

std::vector<std::uint8_t> makeSoundfontBlob() {
  std::vector<std::uint8_t> blob(kSoundfontBytes, 0);
  // file header: u32 drumListBase, u32 sfxListBase, then the inline instrument pointer array at 0x08.
  putU32(blob, 0, static_cast<std::uint32_t>(kDrumList));
  putU32(blob, 4, static_cast<std::uint32_t>(kSfxList));
  putU32(blob, 8, static_cast<std::uint32_t>(kInstr0));
  putU32(blob, 12, static_cast<std::uint32_t>(kInstr1));

  // drum pointer list: 3 slots, 12 bytes + 4 pad bytes to the 16-byte boundary (docs/166 §7.2).
  putU32(blob, kDrumList + 0, static_cast<std::uint32_t>(kDrum0));
  putU32(blob, kDrumList + 4, 0);
  putU32(blob, kDrumList + 8, static_cast<std::uint32_t>(kDrum1));

  // SFX list: 2 SoundEffect records = {u32 sample; f32 tuning}.
  putU32(blob, kSfxList + 0, static_cast<std::uint32_t>(kSampleA));
  putF32(blob, kSfxList + 4, 1.0F);
  putU32(blob, kSfxList + 8, static_cast<std::uint32_t>(kSampleB));
  putF32(blob, kSfxList + 12, 2.0F);

  // instrument 0: normal 36..96, low=sampleB@1.5, normal=sampleA@1.0, high=none, envelope0, decay 0x11.
  blob[kInstr0 + 0] = 0;
  blob[kInstr0 + 1] = 36;
  blob[kInstr0 + 2] = 96;
  blob[kInstr0 + 3] = 0x11;
  putU32(blob, kInstr0 + 4, static_cast<std::uint32_t>(kEnvelope0));
  putU32(blob, kInstr0 + 8, static_cast<std::uint32_t>(kSampleB));
  putF32(blob, kInstr0 + 12, 1.5F);
  putU32(blob, kInstr0 + 16, static_cast<std::uint32_t>(kSampleA));
  putF32(blob, kInstr0 + 20, 1.0F);
  putU32(blob, kInstr0 + 24, 0);
  putF32(blob, kInstr0 + 28, 0.0F);

  // instrument 1: full range 0..127, normal=sampleA@1.0, no envelope (default), decay 0x22.
  blob[kInstr1 + 0] = 0;
  blob[kInstr1 + 1] = 0;
  blob[kInstr1 + 2] = 127;
  blob[kInstr1 + 3] = 0x22;
  putU32(blob, kInstr1 + 4, 0);
  putU32(blob, kInstr1 + 8, 0);
  putF32(blob, kInstr1 + 12, 0.0F);
  putU32(blob, kInstr1 + 16, static_cast<std::uint32_t>(kSampleA));
  putF32(blob, kInstr1 + 20, 1.0F);
  putU32(blob, kInstr1 + 24, 0);
  putF32(blob, kInstr1 + 28, 0.0F);

  // drum 0 (semitone 0): pan 100, decay 0x33, tuned sampleB@1.0, envelope1.
  blob[kDrum0 + 0] = 0x33;
  blob[kDrum0 + 1] = 100;
  blob[kDrum0 + 2] = 0;
  putU32(blob, kDrum0 + 4, static_cast<std::uint32_t>(kSampleB));
  putF32(blob, kDrum0 + 8, 1.0F);
  putU32(blob, kDrum0 + 12, static_cast<std::uint32_t>(kEnvelope1));

  // drum 2 (semitone 2; slot 1 is a null pointer): pan 20, decay 0x44, no sample, default envelope.
  blob[kDrum1 + 0] = 0x44;
  blob[kDrum1 + 1] = 20;
  blob[kDrum1 + 2] = 0;
  putU32(blob, kDrum1 + 4, 0);
  putF32(blob, kDrum1 + 8, 0.0F);
  putU32(blob, kDrum1 + 12, 0);

  // sample A: codec 0 (ADPCM), medium 0 (bank id1), size 0x12 = 2 frames of 9 bytes.
  auto putSample = [&blob](std::size_t offset, int codec, int medium, std::uint32_t size,
                           std::uint32_t sampleAddr) {
    const std::uint32_t bits = (static_cast<std::uint32_t>(codec) << 28) |
                               (static_cast<std::uint32_t>(medium) << 26) | size;
    putU32(blob, offset, bits);
    putU32(blob, offset + 4, sampleAddr);
    putU32(blob, offset + 8, static_cast<std::uint32_t>(kLoop));
    putU32(blob, offset + 12, static_cast<std::uint32_t>(kBook));
  };
  putSample(kSampleA, 0, 0, 0x12, 0x10);
  // sample B: codec 3 (SMALL_ADPCM), medium 1 (bank id2), size 0x0A = 2 frames of 5 bytes.
  putSample(kSampleB, 3, 1, 0x0A, 0x40);

  // the shared loop: start 16, end 64, count -1 (infinite), 128 total frames, 16 predictor-state samples.
  putU32(blob, kLoop + 0, 16);
  putU32(blob, kLoop + 4, 64);
  putU32(blob, kLoop + 8, 0xFFFF'FFFFu);
  putU32(blob, kLoop + 12, 128);
  for (std::size_t i = 0; i < 16; ++i) {
    putS16(blob, kLoop + 0x10 + 2 * i, static_cast<std::int16_t>(100 - 7 * static_cast<int>(i)));
  }

  // envelope 0: (1,127), (10,64), hang; envelope 1: (2,100), restart.
  putS16(blob, kEnvelope0 + 0, 1);
  putS16(blob, kEnvelope0 + 2, 127);
  putS16(blob, kEnvelope0 + 4, 10);
  putS16(blob, kEnvelope0 + 6, 64);
  putS16(blob, kEnvelope0 + 8, -1);
  putS16(blob, kEnvelope0 + 10, 0);
  putS16(blob, kEnvelope1 + 0, 2);
  putS16(blob, kEnvelope1 + 2, 100);
  putS16(blob, kEnvelope1 + 4, -3);
  putS16(blob, kEnvelope1 + 6, 0);

  // the shared book: order 2, 1 predictor, 16 coefficients, then the 8 zero tail bytes (already zero).
  putU32(blob, kBook + 0, 2);
  putU32(blob, kBook + 4, 1);
  for (std::size_t i = 0; i < kBookCoefficients.size(); ++i) {
    putS16(blob, kBook + 8 + 2 * i, kBookCoefficients[i]);
  }
  return blob;
}

SoundfontDescriptor makeDescriptor() {
  SoundfontDescriptor descriptor;
  descriptor.fontId = 7;
  descriptor.numInstruments = 2;  // slots; both real in this fixture
  descriptor.numDrums = 3;        // slots; slot 1 is null -> 2 real
  descriptor.numSfx = 2;
  descriptor.sampleBankIds[0] = 0;
  descriptor.sampleBankIds[1] = 1;
  descriptor.medium = 2;
  descriptor.cachePolicy = 2;
  descriptor.segmentOffset = 0x1000;
  descriptor.segmentSize = static_cast<std::uint32_t>(kSoundfontBytes);
  return descriptor;
}

// Rebuild the blob with one field changed and parse it, expecting a named refusal whose code matches.
void checkSoundfontRefusal(const std::string& what, std::vector<std::uint8_t> blob,
                           const SoundfontDescriptor& descriptor, Code expected) {
  const auto parsed = akseq::codec::n64::parseSoundfont(blob, descriptor);
  check(!parsed.ok() && parsed.error.code == expected,
        what + " -> " + akseq::base::codeName(expected) + (parsed.ok() ? " (accepted!)" : " (" +
                                                                                         parsed.error.detail +
                                                                                         ")"));
}

// ---- fixture A checks: AudioTables -------------------------------------------------------------

void testAudioTables() {
  const auto code = makeCodeSegment();
  const auto addresses = makeAddresses();
  const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
  check(parsed.ok(), "audio tables: synthetic code segment parses" +
                         (parsed.ok() ? std::string() : ": " + parsed.error.detail));
  if (!parsed.ok()) {
    return;
  }
  const AudioTables& tables = *parsed;
  check(tables.soundFontTable.entries.size() == 2, "audio tables: gSoundFontTable has 2 entries");
  check(tables.sequenceTable.entries.size() == 3, "audio tables: gSequenceTable has 3 entries");
  check(tables.sampleBankTable.entries.size() == 2, "audio tables: gSampleBankTable has 2 entries");
  check(tables.sequenceFontTableOffset == kFontTable && tables.sequenceFontTableBytes == 0x20,
        "audio tables: gSequenceFontTable derived length = gSequenceTable - gSequenceFontTable");

  const auto& sf0 = tables.soundFontTable.entries[0];
  check(sf0.romAddr == 0x0100 && sf0.size == 0x20, "audio tables: soundfont 0 offset/size");
  check(sf0.medium == 2 && sf0.cachePolicy == 0, "audio tables: soundfont 0 medium/cachePolicy");
  check(sf0.numInstruments() == 2 && sf0.numDrums() == 1 && sf0.numSfx() == 3,
        "audio tables: soundfont 0 shortData2/3 unpack (2 instruments, 1 drum, 3 SFX)");
  check(sf0.normalSampleBankId() == 0 && sf0.ddSampleBankId() == 0xFF,
        "audio tables: soundfont 0 shortData1 unpack (banks 0/0xFF)");
  const auto& sf1 = tables.soundFontTable.entries[1];
  check(sf1.numInstruments() == 5 && sf1.numDrums() == 0 && sf1.numSfx() == 0,
        "audio tables: soundfont 1 counts");
  check(sf1.normalSampleBankId() == 1 && sf1.ddSampleBankId() == 0xFF,
        "audio tables: soundfont 1 bank ids");

  check(tables.sequenceTable.entries[2].isPointer(), "audio tables: sequence entry 2 is a pointer entry");
  const auto sequenceResolved = akseq::codec::n64::resolveAudioTableEntry(tables.sequenceTable, 2);
  check(sequenceResolved.ok() && *sequenceResolved == 1,
        "audio tables: sequence pointer entry 2 resolves to entry 1");
  const auto bankResolved = akseq::codec::n64::resolveAudioTableEntry(tables.sampleBankTable, 1);
  check(bankResolved.ok() && *bankResolved == 0,
        "audio tables: sample-bank alias entry 1 resolves to entry 0");
  const auto dangling = akseq::codec::n64::resolveAudioTableEntry(tables.sequenceTable, 9);
  check(!dangling.ok() && dangling.error.code == Code::CorruptHeader,
        "audio tables: out-of-range entry index refuses");

  check(tables.sequenceFonts.size() == 3, "audio tables: one font list per sequence entry");
  const auto& list0 = tables.sequenceFonts[0];
  check(list0.offset == 6 && list0.fontIds.size() == 2 && list0.fontIds[0] == 1 && list0.fontIds[1] == 0,
        "audio tables: sequence 0 font list [1,0]");
  check(list0.resolveFontOperand(1) == 0,
        "audio tables: font operand 1 reverses to list[numFonts-1] = id 0 (docs/166 §7.4)");
  check(list0.resolveFontOperand(2) == 1, "audio tables: font operand 2 reverses to id 1");
  check(list0.resolveFontOperand(0) == -1 && list0.resolveFontOperand(3) == -1,
        "audio tables: out-of-range font operands refuse (-1)");
  check(tables.sequenceFonts[1].fontIds.size() == 1 && tables.sequenceFonts[2].fontIds.empty(),
        "audio tables: sequence 1/2 font lists");

  // The explicit-length form must behave like the derived one.
  auto explicitLength = addresses;
  explicitLength.sequenceFontTableLength = 0x20;
  const auto explicitParsed = akseq::codec::n64::parseAudioTables(code, explicitLength);
  check(explicitParsed.ok() && explicitParsed->sequenceFontTableBytes == 0x20,
        "audio tables: explicit sequenceFontTableLength accepted");

  // Deliberate break: the font table address off by one (the locator's classic mistake) must not parse.
  auto badTable = addresses;
  badTable.soundFontTable = static_cast<std::uint32_t>(kSfTable + 1);
  const auto bad = akseq::codec::n64::parseAudioTables(code, badTable);
  check(!bad.ok(), "audio tables: soundfont table address off by one -> named refusal");
}

void testAudioTableRefusals() {
  const auto good = makeCodeSegment();
  auto addresses = makeAddresses();
  const std::string prefix = "audio tables: ";

  {
    auto code = good;
    code.resize(kSfTable + 0x08);
    const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
    check(!parsed.ok() && parsed.error.code == Code::TooSmall, prefix + "truncated header -> TooSmall");
  }
  {
    auto code = good;
    putU16(code, kSfTable, 0xFFFF);  // numEntries = -1
    const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
    check(!parsed.ok() && parsed.error.code == Code::CorruptHeader,
          prefix + "negative numEntries -> CorruptHeader");
  }
  {
    auto code = good;
    putU16(code, kSfTable, 100);
    const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
    check(!parsed.ok() && parsed.error.code == Code::TooSmall, prefix + "entry array overrun -> TooSmall");
  }
  {
    auto code = good;
    code[kSfTable + 8] = 1;  // header pad byte
    const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
    check(!parsed.ok() && parsed.error.code == Code::CorruptHeader,
          prefix + "non-zero table pad -> CorruptHeader");
  }
  {
    auto code = good;
    code[kSfTable + 0x10 + 8] = 7;  // medium
    const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
    check(!parsed.ok() && parsed.error.code == Code::CorruptHeader,
          prefix + "medium outside AudioStorageMedium -> CorruptHeader");
  }
  {
    auto code = good;
    code[kSfTable + 0x10 + 9] = 9;  // cachePolicy
    const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
    check(!parsed.ok() && parsed.error.code == Code::CorruptHeader,
          prefix + "cachePolicy outside AudioCachePolicy -> CorruptHeader");
  }
  {
    auto code = good;
    putU32(code, kSeqTable + 0x30, 5);  // pointer target past the table
    const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
    check(!parsed.ok() && parsed.error.code == Code::CorruptHeader,
          prefix + "pointer target outside the table -> CorruptHeader");
  }
  {
    auto code = good;
    code[kFontTable + 7] = 2;  // font id 2 with only 2 fonts (0..1)
    const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
    check(!parsed.ok() && parsed.error.code == Code::CorruptHeader,
          prefix + "font id outside gSoundFontTable -> CorruptHeader");
  }
  {
    auto code = good;
    addresses.sequenceFontTableLength = 0x0B;  // too short for the list at offset 0x0A
    const auto parsed = akseq::codec::n64::parseAudioTables(code, addresses);
    check(!parsed.ok() && parsed.error.code == Code::CorruptHeader,
          prefix + "font list past the font table -> CorruptHeader");
  }
  {
    auto badAddresses = makeAddresses();
    badAddresses.sequenceFontTableLength = 0;
    badAddresses.sequenceTable = 0x10;  // before the font table -> cannot derive the length
    const auto parsed = akseq::codec::n64::parseAudioTables(good, badAddresses);
    check(!parsed.ok() && parsed.error.code == Code::CorruptHeader,
          prefix + "underivable font-table length -> CorruptHeader");
  }
}

// ---- fixture B checks: the soundfont -----------------------------------------------------------

void testSoundfont() {
  const auto blob = makeSoundfontBlob();
  const auto descriptor = makeDescriptor();
  const auto parsed = akseq::codec::n64::parseSoundfont(blob, descriptor);
  check(parsed.ok(), "soundfont: synthetic soundfont parses" +
                         (parsed.ok() ? std::string() : ": " + parsed.error.detail));
  if (!parsed.ok()) {
    return;
  }
  const Soundfont& font = *parsed;
  check(font.descriptor.fontId == 7 && font.descriptor.numInstruments == 2 &&
            font.descriptor.numDrums == 3 && font.descriptor.numSfx == 2,
        "soundfont: descriptor copied (font 7, 2 instrument slots, 3 drum slots, 2 SFX)");
  check(font.samples.size() == 2, "soundfont: 2 distinct sample headers (deduplicated by offset)");
  if (font.samples.size() != 2) {
    return;
  }
  // Drums are discovered first: drum 0 references sample B (codec 3) before SFX/instruments reach sample A.
  const SoundfontSample& sampleB = font.samples[0];
  const SoundfontSample& sampleA = font.samples[1];
  check(sampleB.codec == 3 && sampleB.medium == 1 && sampleB.size == 0x0A &&
            sampleB.sampleOffset == 0x40 && sampleB.sampleBank == 1,
        "soundfont: sample B (SMALL_ADPCM, medium 1, 10 bytes at bank offset 0x40)");
  check(sampleA.codec == 0 && sampleA.medium == 0 && sampleA.size == 0x12 &&
            sampleA.sampleOffset == 0x10 && sampleA.sampleBank == 0,
        "soundfont: sample A (ADPCM, medium 0, 18 bytes at bank offset 0x10)");
  check(sampleA.loopOffset == kLoop && sampleA.loopNumFrames == 128,
        "soundfont: sample A loop offset and numFrames field");
  check(sampleA.loop.start == 16 && sampleA.loop.end == 64 && sampleA.loop.count == -1 &&
            sampleA.loop.hasState,
        "soundfont: loop header start/end/count=-1 with state");
  check(sampleA.loop.state[0] == 100 && sampleA.loop.state[15] == 100 - 7 * 15,
        "soundfont: loop predictor state[0]/state[15]");
  check(sampleA.bookOffset == kBook && sampleA.book.order == 2 && sampleA.book.predictors == 1 &&
            sampleA.book.coefficients.size() == 16,
        "soundfont: book order/predictors/coefficient count");
  check(sampleA.book.coefficients.front() == 100 && sampleA.book.coefficients.back() == -28,
        "soundfont: book first/last coefficient");

  check(font.drums.size() == 2, "soundfont: 2 real drums (3 slots, slot 1 null)");
  if (font.drums.size() == 2) {
    check(font.drums[0].semitone == 0 && font.drums[0].decayIndex == 0x33 &&
              font.drums[0].pan == 100 && font.drums[0].envelope == static_cast<int>(kEnvelope1),
          "soundfont: drum 0 semitone/decay/pan/envelope");
    check(font.drums[0].sample.sample == 0 && font.drums[0].sample.tuning == 1.0,
          "soundfont: drum 0 tuned sample -> sample index 0 (sample B)");
    check(font.drums[1].semitone == 2 && font.drums[1].sample.sample == -1 &&
              font.drums[1].sample.tuning == 0.0,
          "soundfont: drum 2 null sample (index -1)");
  }
  check(font.soundEffects.size() == 2, "soundfont: SFX list has numSfx entries");
  if (font.soundEffects.size() == 2) {
    check(font.soundEffects[0].sample == 1 && font.soundEffects[0].tuning == 1.0,
          "soundfont: SFX 0 -> sample index 1 (sample A) @1.0");
    check(font.soundEffects[1].sample == 0 && font.soundEffects[1].tuning == 2.0,
          "soundfont: SFX 1 -> sample index 0 (sample B) @2.0");
  }
  check(font.instruments.size() == 2, "soundfont: 2 real instruments (2 slots)");
  if (font.instruments.size() == 2) {
    const auto& instrument0 = font.instruments[0];
    check(instrument0.normalLow == 36 && instrument0.normalHigh == 96 && instrument0.decayIndex == 0x11 &&
              instrument0.envelope == static_cast<int>(kEnvelope0),
          "soundfont: instrument 0 range/decay/envelope offset");
    check(instrument0.low.sample == 0 && instrument0.low.tuning == 1.5 &&
              instrument0.normal.sample == 1 && instrument0.normal.tuning == 1.0 &&
              instrument0.high.sample == -1,
          "soundfont: instrument 0 low/normal/high TunedSamples");
    const auto& instrument1 = font.instruments[1];
    check(instrument1.normalLow == 0 && instrument1.normalHigh == 127 &&
              instrument1.envelope == 0 && instrument1.normal.sample == 1 &&
              instrument1.low.sample == -1 && instrument1.high.sample == -1,
          "soundfont: instrument 1 full range, default envelope, normal sample only");
  }
}

void testSoundfontRefusals() {
  const auto good = makeSoundfontBlob();
  const auto descriptor = makeDescriptor();
  const std::string prefix = "soundfont: ";

  {
    auto blob = good;
    blob.resize(4);
    checkSoundfontRefusal(prefix + "4-byte blob -> TooSmall", blob, descriptor, Code::TooSmall);
  }
  {
    auto blob = good;
    putU32(blob, 0, static_cast<std::uint32_t>(kDrumList + 1));  // unaligned drum list
    checkSoundfontRefusal(prefix + "unaligned drum pointer-list base -> CorruptHeader", blob, descriptor,
                          Code::CorruptHeader);
  }
  {
    auto blob = good;
    blob[kDrumList + 12] = 1;  // pointer-list pad byte
    checkSoundfontRefusal(prefix + "non-zero drum pointer-list pad -> CorruptHeader", blob, descriptor,
                          Code::CorruptHeader);
  }
  {
    auto blob = good;
    putU32(blob, 8, static_cast<std::uint32_t>(kInstr0 + 1));  // unaligned instrument pointer
    checkSoundfontRefusal(prefix + "unaligned instrument pointer -> CorruptHeader", blob, descriptor,
                          Code::CorruptHeader);
  }
  {
    auto blob = good;
    putU32(blob, kSampleA + 12, 0);  // no AdpcmBook offset
    checkSoundfontRefusal(prefix + "sample with no book offset -> CorruptHeader", blob, descriptor,
                          Code::CorruptHeader);
  }
  {
    auto blob = good;
    putU32(blob, kBook, 0);  // order 0
    checkSoundfontRefusal(prefix + "book order 0 -> CorruptHeader", blob, descriptor, Code::CorruptHeader);
  }
  {
    auto blob = good;
    putU32(blob, kBook, 9);  // order beyond the decoder's documented 1..8
    checkSoundfontRefusal(prefix + "book order 9 -> CorruptHeader", blob, descriptor, Code::CorruptHeader);
  }
  {
    auto blob = good;
    blob[kBook + 0x28] = 1;  // non-zero 8-byte tail padding after the book
    checkSoundfontRefusal(prefix + "non-zero book tail padding -> CorruptHeader", blob, descriptor,
                          Code::CorruptHeader);
  }
  {
    auto blob = good;
    putU32(blob, kSampleA, (1u << 24) | 0x12u);  // isRelocated bit set
    checkSoundfontRefusal(prefix + "relocated sample header -> CorruptHeader", blob, descriptor,
                          Code::CorruptHeader);
  }
  {
    auto blob = good;
    putU32(blob, kSampleA, (7u << 28) | 0x12u);  // codec 7 (outside 0..5)
    checkSoundfontRefusal(prefix + "sample codec 7 -> UnsupportedValue", blob, descriptor,
                          Code::UnsupportedValue);
  }
  {
    auto blob = good;
    putU32(blob, kInstr0 + 4, static_cast<std::uint32_t>(kEnvelope0 + 1));  // unaligned envelope
    checkSoundfontRefusal(prefix + "unaligned envelope offset -> CorruptHeader", blob, descriptor,
                          Code::CorruptHeader);
  }
  {
    auto blob = good;
    putU32(blob, kInstr0 + 4, static_cast<std::uint32_t>(kSoundfontBytes));
    checkSoundfontRefusal(prefix + "envelope past the blob -> TooSmall", blob, descriptor, Code::TooSmall);
  }
  {
    auto blob = good;
    putU32(blob, kDrumList, static_cast<std::uint32_t>(kSoundfontBytes));  // drum struct past end
    checkSoundfontRefusal(prefix + "drum struct past the blob -> TooSmall", blob, descriptor, Code::TooSmall);
  }
  {
    auto blob = good;
    putU32(blob, 0, 0);  // zero drum list base with numDrums = 3
    checkSoundfontRefusal(prefix + "zero drum list base -> CorruptHeader", blob, descriptor,
                          Code::CorruptHeader);
  }
}

// ---- sample-span resolution ---------------------------------------------------------------------

void testSampleSpans() {
  const auto blob = makeSoundfontBlob();
  const auto descriptor = makeDescriptor();
  const auto parsed = akseq::codec::n64::parseSoundfont(blob, descriptor);
  if (!parsed.ok() || parsed->samples.size() != 2) {
    check(false, "sample spans: fixture did not parse (earlier failure)");
    return;
  }
  const std::vector<std::uint8_t> bank1(0x100, 0);
  const std::vector<std::uint8_t> bank2(0x100, 0);
  const SoundfontSample& sampleA = parsed->samples[1];
  const SoundfontSample& sampleB = parsed->samples[0];

  const auto spanA = akseq::codec::n64::resolveSampleSpan(sampleA, bank1, bank2);
  check(spanA.ok() && spanA->bankOffset == 0x10 && spanA->bytes == 0x12 && spanA->vadpcmFrames == 2 &&
            spanA->pcmSamples == 32,
        "sample spans: ADPCM sample A resolves to bank1 offset 0x10, 2 frames / 32 samples");
  const auto spanB = akseq::codec::n64::resolveSampleSpan(sampleB, bank1, bank2);
  check(spanB.ok() && spanB->bankOffset == 0x40 && spanB->bytes == 0x0A && spanB->vadpcmFrames == 2 &&
            spanB->pcmSamples == 32,
        "sample spans: SMALL_ADPCM sample B resolves to bank2 offset 0x40 (medium=1)");

  // Two-bank law at resolution level: medium=1 with an empty bank2 refuses.
  const auto missing = akseq::codec::n64::resolveSampleSpan(sampleB, bank1, {});
  check(!missing.ok() && missing.error.code == Code::CorruptHeader,
        "sample spans: medium selects a missing bank -> CorruptHeader");

  // Uncompressed codecs carry a bytes-per-sample unit instead of frames.
  SoundfontSample s16Sample;
  s16Sample.codec = static_cast<int>(SampleCodec::S16);
  s16Sample.medium = 0;
  s16Sample.size = 0x08;
  s16Sample.sampleOffset = 0x20;
  const auto spanS16 = akseq::codec::n64::resolveSampleSpan(s16Sample, bank1, bank2);
  check(spanS16.ok() && spanS16->pcmSamples == 4,
        "sample spans: CODEC_S16 payload of 8 bytes -> 4 PCM samples");
  s16Sample.codec = static_cast<int>(SampleCodec::S16);
  s16Sample.size = 0x07;  // odd: not a whole number of 16-bit samples
  const auto spanOdd = akseq::codec::n64::resolveSampleSpan(s16Sample, bank1, bank2);
  check(!spanOdd.ok() && spanOdd.error.code == Code::CorruptHeader,
        "sample spans: 16-bit codec with an odd byte size -> CorruptHeader");

  SoundfontSample s8Sample;
  s8Sample.codec = static_cast<int>(SampleCodec::S8);
  s8Sample.medium = 0;
  s8Sample.size = 5;
  s8Sample.sampleOffset = 1;
  const auto spanS8 = akseq::codec::n64::resolveSampleSpan(s8Sample, bank1, bank2);
  check(spanS8.ok() && spanS8->pcmSamples == 5,
        "sample spans: CODEC_S8 payload of 5 bytes -> 5 PCM samples");

  // The two codecs this module refuses by name (docs/166 §7.3 does not state CODEC_REVERB geometry).
  SoundfontSample reverb;
  reverb.codec = static_cast<int>(SampleCodec::Reverb);
  reverb.medium = 0;
  reverb.size = 0x12;
  reverb.sampleOffset = 0;
  const auto spanReverb = akseq::codec::n64::resolveSampleSpan(reverb, bank1, bank2);
  check(!spanReverb.ok() && spanReverb.error.code == Code::UnsupportedValue &&
            spanReverb.error.detail.find("REVERB") != std::string::npos,
        "sample spans: CODEC_REVERB -> UnsupportedValue (named, not guessed)");
  SoundfontSample unknown;
  unknown.codec = 9;
  unknown.size = 0x12;
  const auto spanUnknown = akseq::codec::n64::resolveSampleSpan(unknown, bank1, bank2);
  check(!spanUnknown.ok() && spanUnknown.error.code == Code::UnsupportedValue,
        "sample spans: codec 9 -> UnsupportedValue");

  // Out-of-range payload and a size that is not a whole frame.
  SoundfontSample beyond;
  beyond.codec = static_cast<int>(SampleCodec::Adpcm);
  beyond.size = 0x12;
  beyond.sampleOffset = 0xF0;
  const auto spanBeyond = akseq::codec::n64::resolveSampleSpan(beyond, bank1, bank2);
  check(!spanBeyond.ok() && spanBeyond.error.code == Code::CorruptHeader,
        "sample spans: payload past the bank -> CorruptHeader");
  SoundfontSample ragged;
  ragged.codec = static_cast<int>(SampleCodec::Adpcm);
  ragged.size = 10;  // measured OoT sizes are ragged: 1 whole frame + 1 tail byte
  ragged.sampleOffset = 0;
  const auto spanRagged = akseq::codec::n64::resolveSampleSpan(ragged, bank1, bank2);
  check(spanRagged.ok() && spanRagged->vadpcmFrames == 1 && spanRagged->remainderBytes == 1 &&
            spanRagged->pcmSamples == 16,
        "sample spans: ragged ADPCM size decodes whole frames and reports the tail (docs/170 §8)");
}

void testSetLevelSampleSpans() {
  const auto code = makeCodeSegment();
  const auto addresses = makeAddresses();
  const auto tables = akseq::codec::n64::parseAudioTables(code, addresses);
  if (!tables.ok()) {
    check(false, "set-level spans: audio tables fixture did not parse");
    return;
  }
  const auto blob = makeSoundfontBlob();
  const auto font = akseq::codec::n64::parseSoundfont(blob, makeDescriptor());
  if (!font.ok() || font->samples.size() != 2) {
    check(false, "set-level spans: soundfont fixture did not parse");
    return;
  }
  const std::vector<std::uint8_t> audiotable(0x300, 0);
  const SoundfontSample& sampleA = font->samples[1];
  const auto span = akseq::codec::n64::resolveSampleSpan(sampleA, font->descriptor, *tables, audiotable);
  check(span.ok() && span->sampleBank == 0 && span->vadpcmFrames == 2,
        "set-level spans: sample A resolves through gSampleBankTable entry 0");
  const SoundfontSample& sampleB = font->samples[0];
  const auto aliasSpan = akseq::codec::n64::resolveSampleSpan(sampleB, font->descriptor, *tables, audiotable);
  check(aliasSpan.ok() && aliasSpan->sampleBank == 1 && aliasSpan->bankOffset == 0x40,
        "set-level spans: sample B follows the sample-bank alias (id 1 -> entry 0)");

  SoundfontDescriptor noBank = font->descriptor;
  noBank.sampleBankIds[1] = 0xFF;  // medium 1 names no bank
  const auto missing = akseq::codec::n64::resolveSampleSpan(sampleB, noBank, *tables, audiotable);
  check(!missing.ok() && missing.error.code == Code::CorruptHeader,
        "set-level spans: descriptor without a bank for the medium -> CorruptHeader");

  const std::vector<std::uint8_t> tinyAudiotable(0x10, 0);  // bank entry says 0x200 bytes
  const auto past = akseq::codec::n64::resolveSampleSpan(sampleA, font->descriptor, *tables, tinyAudiotable);
  check(!past.ok() && past.error.code == Code::CorruptHeader,
        "set-level spans: sample-bank span past the Audiotable -> CorruptHeader");
}

// ---- optional manual probe over the local extracted OoT set (never CI) ---------------------------

std::vector<std::uint8_t> readWholeFile(const std::string& path) {
  std::ifstream stream(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(stream),
                                   std::istreambuf_iterator<char>());
}

void manualProbe() {
  std::string base;
#if defined(_MSC_VER)
  char* rawDirectory = nullptr;
  std::size_t directoryLength = 0;
  if (_dupenv_s(&rawDirectory, &directoryLength, "AKSEQ_N64_SOUNDFONT_PROBE") != 0 ||
      rawDirectory == nullptr) {
    return;  // CI path: the probe is opt-in and reads no files
  }
  base.assign(rawDirectory);
  std::free(rawDirectory);
#else
  const char* rawDirectory = std::getenv("AKSEQ_N64_SOUNDFONT_PROBE");
  if (rawDirectory == nullptr || rawDirectory[0] == '\0') {
    return;  // CI path: the probe is opt-in and reads no files
  }
  base.assign(rawDirectory);
#endif
  if (base.empty()) {
    return;
  }
  std::printf("[M] manual probe: reading extracted OoT segments from %s (gitignored, not committed)\n",
              base.c_str());
  const auto code = readWholeFile(base + "/code");
  const auto bank = readWholeFile(base + "/Audiobank");
  const auto audiotable = readWholeFile(base + "/Audiotable");
  check(!code.empty() && !bank.empty() && !audiotable.empty(), "[M] probe: read code/Audiobank/Audiotable");
  if (code.empty() || bank.empty() || audiotable.empty()) {
    return;
  }

  // OoT ntsc-1.1 per-version code-segment offsets (docs/166 §2.4: symbol VRAM - code_vram 0x800110A0).
  AudioTableAddresses addresses;
  addresses.soundFontTable = 0x102860;
  addresses.sequenceFontTable = 0x102AD0;
  addresses.sequenceTable = 0x102C90;
  addresses.sampleBankTable = 0x103380;
  addresses.sequenceFontTableLength = 0x1C0;
  const auto tables = akseq::codec::n64::parseAudioTables(code, addresses);
  check(tables.ok(), "[M] probe: OoT AudioTables parse");
  if (!tables.ok()) {
    return;
  }
  std::printf("[M] probe tables: soundfonts=%zu sequences=%zu sampleBanks=%zu sequenceFonts=%zu\n",
              tables->soundFontTable.entries.size(), tables->sequenceTable.entries.size(),
              tables->sampleBankTable.entries.size(), tables->sequenceFonts.size());
  check(tables->soundFontTable.entries.size() == 38 && tables->sequenceTable.entries.size() == 110 &&
            tables->sampleBankTable.entries.size() == 7 && tables->sequenceFonts.size() == 110,
        "[M] probe: OoT table counts 38/110/7/110 (docs/166 §3.5)");

  std::set<std::string> distinctSamples;
  std::set<std::string> distinctBooks;
  std::set<std::string> distinctLoops;
  int realInstruments = 0;
  int realDrums = 0;
  int fontSfx = 0;
  int sampleHeaders = 0;
  std::uint64_t distinctBytes = 0;
  int codecAdpcm = 0;
  int codecSmall = 0;
  std::uint64_t vadpcmFrames = 0;
  std::uint64_t vadpcmFramesCeil = 0;
  std::uint64_t raggedTailBytes = 0;
  int parseFailures = 0;
  std::array<std::set<std::string>, 8> bankOffsets{};
  std::array<std::uint64_t, 8> bankBytes{};
  for (std::size_t i = 0; i < tables->soundFontTable.entries.size(); ++i) {
    const auto resolved = akseq::codec::n64::resolveAudioTableEntry(tables->soundFontTable,
                                                                   static_cast<int>(i));
    if (!resolved.ok()) {
      ++parseFailures;
      continue;
    }
    const auto& entry = tables->soundFontTable.entries[static_cast<std::size_t>(*resolved)];
    const std::uint64_t offset = static_cast<std::uint64_t>(tables->soundFontTable.romAddr) + entry.romAddr;
    if (offset + entry.size > bank.size()) {
      ++parseFailures;
      continue;
    }
    const auto font = akseq::codec::n64::parseSoundfont(
        std::span<const std::uint8_t>(bank.data() + static_cast<std::size_t>(offset), entry.size),
        akseq::codec::n64::describeSoundfont(entry, static_cast<int>(i)));
    if (!font.ok()) {
      std::printf("[M] probe: font %zu parse refused: %s\n", i, font.error.detail.c_str());
      ++parseFailures;
      continue;
    }
    realInstruments += static_cast<int>(font->instruments.size());
    realDrums += static_cast<int>(font->drums.size());
    fontSfx += static_cast<int>(font->soundEffects.size());
    sampleHeaders += static_cast<int>(font->samples.size());
    for (const SoundfontSample& sample : font->samples) {
      const auto span = akseq::codec::n64::resolveSampleSpan(sample, font->descriptor, *tables, audiotable);
      if (!span.ok()) {
        std::printf("[M] probe: font %zu sample refused: %s\n", i, span.error.detail.c_str());
        ++parseFailures;
        continue;
      }
      // Physical (bank, offset, size) identity: what the decomp extractor accounts per sample bank. The
      // per-bank counts are printed so the probe can be compared with docs/170 §8's bank table.
      const auto resolvedBank =
          akseq::codec::n64::resolveAudioTableEntry(tables->sampleBankTable, span->sampleBank);
      if (!resolvedBank.ok()) {
        ++parseFailures;
        continue;
      }
      const int physicalBank = *resolvedBank;
      if (physicalBank >= 0 && physicalBank < static_cast<int>(bankOffsets.size())) {
        const std::string offsetKey =
            std::to_string(span->bankOffset) + ":" + std::to_string(span->bytes);
        if (bankOffsets[static_cast<std::size_t>(physicalBank)].insert(offsetKey).second) {
          bankBytes[static_cast<std::size_t>(physicalBank)] += span->bytes;
        }
      }
      // docs/170 §8's distinct-payload law: a sample's identity for the corpus count is its byte span
      // (offset, size). The measured corpus contains exactly one cross-bank duplicate — bank 0's
      // (offset 0, size 23,752) payload is also bank 2's single sample — and docs/170 counts it once
      // (bank table: 432 + 1 there; bank 0 physically references 433 sample headers).
      std::string key = std::to_string(span->bankOffset) + ":" + std::to_string(span->bytes);
      if (distinctSamples.insert(key).second) {
        distinctBytes += span->bytes;
        if (sample.codec == static_cast<int>(SampleCodec::Adpcm)) {
          ++codecAdpcm;
        } else if (sample.codec == static_cast<int>(SampleCodec::SmallAdpcm)) {
          ++codecSmall;
        }
        vadpcmFrames += span->vadpcmFrames;
        raggedTailBytes += span->remainderBytes;
        if (span->remainderBytes != 0) {
          ++vadpcmFramesCeil;  // count of ragged samples; the ceil-frame total is floor + this
        }
      }
      std::string bookKey(1, static_cast<char>(sample.book.order));
      bookKey.append(std::to_string(sample.book.predictors));
      for (const std::int16_t coefficient : sample.book.coefficients) {
        bookKey.append(std::to_string(coefficient));
        bookKey.push_back(',');
      }
      distinctBooks.insert(bookKey);
      std::string loopKey = std::to_string(sample.loop.start) + ":" + std::to_string(sample.loop.end) +
                            ":" + std::to_string(sample.loop.count) + ":" +
                            std::to_string(sample.loop.hasState);
      if (sample.loop.hasState) {
        for (const std::int16_t state : sample.loop.state) {
          loopKey.append(std::to_string(state));
          loopKey.push_back(',');
        }
      }
      distinctLoops.insert(loopKey);
    }
  }
  for (std::size_t bankIndex = 0; bankIndex < bankOffsets.size(); ++bankIndex) {
    if (!bankOffsets[bankIndex].empty()) {
      std::printf("[M] probe bank %zu: %zu physical sample headers, %llu bytes\n", bankIndex,
                  bankOffsets[bankIndex].size(),
                  static_cast<unsigned long long>(bankBytes[bankIndex]));
    }
  }
  std::printf(
      "[M] probe note: docs/170 §8 counts bank 0 as 432 and bank 2 as 1 sample; the physical header counts\n"
      "    above are 433 and 1 because bank 0's (offset 0, size 23,752) byte span duplicates bank 2's sample;\n"
      "    the distinct-payload total below dedupes that single cross-bank duplicate (offset:size identity).\n");
  std::printf(
      "[M] probe census: fonts=%zu sampleHeaders=%d realInstruments=%d realDrums=%d fontSfx=%d "
      "distinctSamples=%zu distinctBytes=%llu adpcm=%d small=%d frames=%llu ceilFrames=%llu "
      "raggedTailBytes=%llu books=%zu loops=%zu failures=%d\n",
      tables->soundFontTable.entries.size(), sampleHeaders, realInstruments, realDrums, fontSfx,
      distinctSamples.size(), static_cast<unsigned long long>(distinctBytes), codecAdpcm, codecSmall,
      static_cast<unsigned long long>(vadpcmFrames),
      static_cast<unsigned long long>(vadpcmFrames + vadpcmFramesCeil), 
      static_cast<unsigned long long>(raggedTailBytes), distinctBooks.size(), distinctLoops.size(),
      parseFailures);
  check(parseFailures == 0, "[M] probe: every OoT soundfont/sample parses and resolves");
  check(sampleHeaders == 712, "[M] probe: 712 sample headers (docs/170 §8.1: 712)");
  check(realInstruments == 393, "[M] probe: 393 real instruments (docs/170 §8: 393)");
  check(realDrums == 1007, "[M] probe: 1007 real drums (docs/170 §8: 1007)");
  check(fontSfx == 177, "[M] probe: 177 font SFX entries (docs/170 §8: 177)");
  check(distinctSamples.size() == 451, "[M] probe: 451 distinct sample payloads (docs/170 §8: 451)");
  check(distinctBytes == 4544790ull, "[M] probe: 4,544,790 distinct compressed sample bytes (docs/170 §8)");
  check(vadpcmFrames == 548660ull, "[M] probe: 548,660 VADPCM frames (docs/170 §8)");
  check(codecAdpcm == 365 && codecSmall == 86,
        "[M] probe: codec split 365 ADPCM + 86 SMALL_ADPCM (docs/170 §8)");
  std::printf("[M] probe: distinct codebooks=%zu (docs/170 §8: 113), distinct loops=%zu (docs/170: 398)\n",
              distinctBooks.size(), distinctLoops.size());
}

}  // namespace

int main() {
  std::printf("n64_soundfont: Zelda64 AudioTables + soundfont parser tests (synthetic, CI-runnable)\n");
  testAudioTables();
  testAudioTableRefusals();
  testSoundfont();
  testSoundfontRefusals();
  testSampleSpans();
  testSetLevelSampleSpans();
  manualProbe();

  if (gFailures == 0) {
    std::printf("n64_soundfont: PASS (all checks)\n");
    return 0;
  }
  std::printf("n64_soundfont: FAIL (%d checks)\n", gFailures);
  return 1;
}
