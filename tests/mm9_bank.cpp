// Akao Sequencer — Wii JAudio2 sample side: RBNK bank, RWAR/BRWAV waves, RWSD wave sounds (MM9-BANK).
//
// SYNTHETIC SECTION (always runs, no game data): hand-built RBNK / RWAR / RWSD documents whose bytes are the
// layouts measured on MM9's archive (rbnk.h). Each check is the kind that fails if the corresponding rule is
// dropped:
//   * a bank reference's offset is relative to the DATA LIST, not to the entry and not to the file: the
//     builder places its records after the list, so an off-by-8 base lands every instrument on wrong bytes;
//   * a key-range table's key byte is the range's UPPER bound (two ranges from keys 47 and 127) and a key
//     outside every range clamps to the nearest one — both asserted through instrumentForProgramKey;
//   * the drum kit is an IndexTable whose keys are its own slots (0..1 here, 0..127 in MM9);
//   * PCM8 is SIGNED and scales as `int8 << 8`; PCM16 is big-endian; an ADPCM4 frame is 8 bytes / 14 samples
//     whose HEADER's high nibble selects the predictor pair and low nibble the scale, with the predictor
//     rounded at 2^11 — the synthetic ADPCM block pins those facts, and a header naming pair 15 of an 8-pair
//     book is a named refusal;
//   * a wave's sample count comes from `nibbles` by its encoding's law (14 samples per 16 ADPCM nibbles);
//   * the RWSD sound list, its wave-sound info and its note record (waveIndex/originalKey/volume/ADSR);
//   * the WAV writer's header fields and its sample round-trip;
//   * the hub material: one sample per referenced wave in SOURCE encoding, one instrument per program with
//     the bank's key regions.
//
// FIXTURE-GATED SECTION: when AKSEQ_MM9_BANK_DIR names the extracted BRSAR bodies (scratch/mm9/brsar) and
// AKSEQ_MM9_ORACLE_DIR names the user's oracle folder, the real bank is decoded and the measured numbers are
// asserted. Without them the test returns 3 so CTest reports SKIPPED — never a vacuous PASS (the synthetic
// checks must pass first).
//
// THE ORACLE COMPARISON is the strongest evidence in this file: the user's Sample_*.wav files are 16-bit PCM
// exports of individual waves of the BGM wave archive. Eight are matched by wave index (Sample_0001 is wave 1,
// Sample_0019 wave 19, Sample_0036..0041 waves 36..41) and the decoded PCM is compared SAMPLE BY SAMPLE —
// same rate, same length, RMS error 0. That is what fixes PCM8 = signed << 8 rather than a guess.
//
// The SF2/DLS in the same folder look generic (the SF2's INAM is "SynthFile" and every song has an identical
// 819,000-byte DLS / 1,584,698-byte SF2), but they are machine-generated exports of THIS bank: 19 SF2 presets
// named "Instr bnk0 num<N>" for the bank's 19 program slots, one "Sample_NNNN" header per wave, and — asserted
// below — all 72 sample headers agree with our decode on frame count, rate and root key. The DLS carries the
// same 72 waves with the two ADPCM ones already decoded to PCM16 at 503 and 127 frames, which is the same
// sample count our ADPCM law produces. They are therefore a structural oracle (programs, sample count, rate,
// root key), not a sample-content oracle; the WAVs are that.

#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
// std::getenv is the project's fixture-switch idiom (tests/gc_codec.cpp); MSVC's deprecation note is noise here.
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "akseq/codec/wii/rbnk.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::wii::buildHubMaterial;
using akseq::codec::wii::decodeWave;
using akseq::codec::wii::encodeWav16Mono;
using akseq::codec::wii::instrumentForProgramKey;
using akseq::codec::wii::parseBank;
using akseq::codec::wii::parseWaveArchive;
using akseq::codec::wii::parseWaveSound;
using akseq::codec::wii::RbnkBank;
using akseq::codec::wii::Wave;
using akseq::codec::wii::WaveArchive;
using akseq::codec::wii::WaveEncoding;
using akseq::codec::wii::waveEncodingName;

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL  %s\n", what);
    ++failures;
  }
}

void checkEq(long long actual, long long expected, const char* what) {
  if (actual != expected) {
    std::printf("FAIL  %s (got %lld, expected %lld)\n", what, actual, expected);
    ++failures;
  }
}

// ---------------------------------------------------------------- byte helpers -----------------------------

void append16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value >> 8));
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void append32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void patch32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((value >> (24 - i * 8)) & 0xFF);
  }
}

void appendTag(std::vector<std::uint8_t>& out, const char* tag) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(tag[i]));
}

void appendZeros(std::vector<std::uint8_t>& out, std::size_t count) {
  out.insert(out.end(), count, 0);
}

// A ruint (8 bytes): refType 1 = offset from the owning list, then the node's data type and the offset.
void writeRuint(std::vector<std::uint8_t>& out, std::size_t at, std::uint8_t dataType, std::size_t target,
                std::size_t listBase) {
  out[at] = 1;
  out[at + 1] = dataType;
  out[at + 2] = 0;
  out[at + 3] = 0;
  patch32(out, at + 4, static_cast<std::uint32_t>(target - listBase));
}

// One 0x30-byte instrument parameter block.
void appendInstParam(std::vector<std::uint8_t>& out, std::int32_t waveIndex, std::uint8_t originalKey,
                     std::uint8_t volume, std::uint8_t pan) {
  append32(out, static_cast<std::uint32_t>(waveIndex));
  out.push_back(127);  // attack
  out.push_back(127);  // decay
  out.push_back(127);  // sustain
  out.push_back(127);  // release
  out.push_back(0);    // hold
  out.push_back(0);    // waveDataLocationType
  out.push_back(0);    // noteOffType
  out.push_back(0);    // alternateAssign
  out.push_back(originalKey);
  out.push_back(volume);
  out.push_back(pan);
  out.push_back(0);            // surroundPan
  append32(out, 0x3F800000u);  // pitch = 1.0f
  appendZeros(out, 0x1C);      // lfo / graphEnv / randomizer refs + reserved
}

// ---------------------------------------------------------------- synthetic bank ---------------------------

// Layout (all offsets absolute): header 0x00..0x1F, DATA 0x20, list count 0x28, four entries 0x2C..0x4B,
// then the records from 0x4C — each position below is captured as the document is built, so the layout and
// the references cannot drift apart.
constexpr std::size_t kBankDataOffset = 0x20;
constexpr std::size_t kBankListBase = kBankDataOffset + 8;  // the RuintList's own address
constexpr std::size_t kBankEntriesAt = 0x2C;

std::vector<std::uint8_t> buildSyntheticBank() {
  std::vector<std::uint8_t> doc;
  doc.resize(0x20);
  doc[0] = 'R';
  doc[1] = 'B';
  doc[2] = 'N';
  doc[3] = 'K';
  doc[4] = 0xFE;
  doc[5] = 0xFF;
  doc[6] = 0x01;
  doc[7] = 0x02;  // version 0x0102
  doc[0x0C] = 0x00;
  doc[0x0D] = 0x20;  // header size
  doc[0x0E] = 0x00;
  doc[0x0F] = 0x01;  // numEntries
  appendTag(doc, "DATA");
  append32(doc, 0);  // DATA length (patched)
  append32(doc, 4);  // four program slots
  appendZeros(doc, 4 * 8);
  check(doc.size() == kBankEntriesAt + 4 * 8, "the synthetic bank's four list entries fill the list header");
  const std::size_t drum0At = doc.size();
  appendInstParam(doc, 10, 60, 127, 64);
  const std::size_t drum1At = doc.size();
  appendInstParam(doc, 11, 72, 96, 32);
  const std::size_t indexAt = doc.size();
  doc.push_back(0);  // min key
  doc.push_back(1);  // max key
  appendZeros(doc, 2);
  appendZeros(doc, 2 * 8);  // two refs (patched)
  const std::size_t rangeAt = doc.size();
  doc.push_back(2);    // count
  doc.push_back(47);   // range 0 upper key
  doc.push_back(127);  // range 1 upper key
  doc.push_back(0);    // padding to 4
  appendZeros(doc, 2 * 8);  // two refs (patched)
  const std::size_t range0At = doc.size();
  appendInstParam(doc, 0, 36, 127, 64);
  const std::size_t range1At = doc.size();
  appendInstParam(doc, 1, 60, 127, 64);
  const std::size_t bareAt = doc.size();
  appendInstParam(doc, 20, 60, 127, 64);
  const std::size_t end = doc.size();

  // The four list entries: program 0 = drum kit, 1 = key split, 2 = empty slot, 3 = bare InstParam.
  writeRuint(doc, kBankEntriesAt, 3, indexAt, kBankListBase);
  writeRuint(doc, kBankEntriesAt + 8, 2, rangeAt, kBankListBase);
  writeRuint(doc, kBankEntriesAt + 16, 0, kBankListBase, kBankListBase);
  writeRuint(doc, kBankEntriesAt + 24, 1, bareAt, kBankListBase);
  // The IndexTable's two refs, then the RangeTable's two.
  writeRuint(doc, indexAt + 4, 1, drum0At, kBankListBase);
  writeRuint(doc, indexAt + 12, 1, drum1At, kBankListBase);
  writeRuint(doc, rangeAt + 4, 1, range0At, kBankListBase);
  writeRuint(doc, rangeAt + 12, 1, range1At, kBankListBase);

  const std::uint32_t dataLength = static_cast<std::uint32_t>(end - kBankDataOffset);
  patch32(doc, 0x10, static_cast<std::uint32_t>(kBankDataOffset));
  patch32(doc, 0x14, dataLength);
  patch32(doc, 0x18, 0);  // waveOffset: the waves live in a separate RWAR
  patch32(doc, 0x1C, 0);
  patch32(doc, 8, static_cast<std::uint32_t>(dataLength + 0x20));
  patch32(doc, 0x24, dataLength);
  return doc;
}

void checkSyntheticBank() {
  const std::vector<std::uint8_t> doc = buildSyntheticBank();
  const auto parsed = parseBank(doc);
  check(parsed.ok(), "synthetic bank parses");
  if (!parsed.ok()) {
    std::printf("      %s\n", parsed.error.detail.c_str());
    return;
  }
  const RbnkBank& bank = parsed.value;
  checkEq(bank.version, 0x0102, "bank version");
  checkEq(bank.declaredEntries, 1, "bank header numEntries");
  checkEq(bank.listCount, 4, "bank list count");
  checkEq(static_cast<long long>(bank.programs.size()), 3, "three programs carry an instrument");
  checkEq(bank.drumProgram, 0, "program 0 is the drum kit (IndexTable)");
  checkEq(static_cast<long long>(bank.usedWaveIndices.size()), 5, "five distinct wave indices are referenced");
  if (bank.usedWaveIndices.size() == 5) {
    checkEq(bank.usedWaveIndices[0], 0, "wave 0 is the first used index");
    checkEq(bank.usedWaveIndices[4], 20, "wave 20 is the last used index");
  }
  const auto* drumKey1 = instrumentForProgramKey(bank, 0, 1);
  check(drumKey1 != nullptr && drumKey1->waveIndex == 11 && drumKey1->originalKey == 72,
        "drum key 1 plays wave 11 at original key 72");
  const auto* drumKey0 = instrumentForProgramKey(bank, 0, 0);
  check(drumKey0 != nullptr && drumKey0->waveIndex == 10, "drum key 0 plays wave 10");
  const auto* low = instrumentForProgramKey(bank, 1, 0);
  check(low != nullptr && low->waveIndex == 0 && low->originalKey == 36, "key 0 of program 1 is wave 0");
  const auto* split = instrumentForProgramKey(bank, 1, 47);
  check(split != nullptr && split->waveIndex == 0, "key 47 is still the low range");
  const auto* high = instrumentForProgramKey(bank, 1, 48);
  check(high != nullptr && high->waveIndex == 1 && high->originalKey == 60, "key 48 of program 1 is wave 1");
  const auto* clamped = instrumentForProgramKey(bank, 1, 127);
  check(clamped != nullptr && clamped->waveIndex == 1, "key 127 of program 1 clamps to the last range");
  const auto* bare = instrumentForProgramKey(bank, 3, 60);
  check(bare != nullptr && bare->waveIndex == 20, "program 3 is a bare InstParam");
  check(instrumentForProgramKey(bank, 2, 60) == nullptr, "the empty program has no instrument");
  check(instrumentForProgramKey(bank, 99, 60) == nullptr, "an out-of-range program has no instrument");

  check(parseBank(std::span<const std::uint8_t>()).error.code == Code::TooSmall, "an empty bank is TooSmall");
  std::vector<std::uint8_t> bad = doc;
  bad[0] = 'X';
  check(parseBank(bad).error.code == Code::BadSignature, "a wrong magic is BadSignature");
  bad = doc;
  bad[6] = 0x09;
  bad[7] = 0x09;
  check(parseBank(bad).error.code == Code::UnsupportedVersion, "a wrong bank version is UnsupportedVersion");
  bad = doc;
  bad[4] = 0xFF;
  bad[5] = 0xFE;
  check(parseBank(bad).error.code == Code::UnsupportedVersion, "a little-endian bank is UnsupportedVersion");
  bad = doc;
  patch32(bad, 0x10, 0x1000);
  check(parseBank(bad).error.code == Code::CorruptHeader, "a data offset outside the file is CorruptHeader");

  // A slot whose reference leaves the file is a named skip, not a whole-bank refusal.
  bad = doc;
  patch32(bad, 0x30, 0x007FFFFF);  // program 0's reference offset
  const auto partial = parseBank(bad);
  check(partial.ok(), "a broken program slot does not refuse the bank");
  if (partial.ok()) {
    check(partial.value.programs.size() == 2, "the broken program slot is skipped");
    check(!partial.value.notProjected.empty(), "the skipped slot is named");
  }
}

// ---------------------------------------------------------------- synthetic waves --------------------------

struct WaveSpec {
  WaveEncoding encoding = WaveEncoding::Pcm8;
  std::uint32_t sampleRate = 44100;
  bool loops = false;
  std::uint32_t loopStartNibbles = 0;
  std::uint32_t nibbles = 0;
  std::vector<std::uint8_t> payload;
  std::array<std::int16_t, 16> coefficients{};
};

// One complete BRWAV document: header, INFO (WaveInfo + channel table + channel info + optional ADPCM info)
// and DATA.
std::vector<std::uint8_t> buildBrwav(const WaveSpec& spec) {
  const std::size_t infoFixed = 8 + 0x1C + 4 + 0x1C;
  const std::size_t adpcmBytes = spec.encoding == WaveEncoding::Adpcm4 ? 0x30 : 0;
  const std::size_t infoSize = (infoFixed + adpcmBytes + 0x1F) & ~static_cast<std::size_t>(0x1F);
  const std::size_t dataOffset = 0x20 + infoSize;
  const std::size_t dataSize = (8 + spec.payload.size() + 0x1F) & ~static_cast<std::size_t>(0x1F);

  std::vector<std::uint8_t> out;
  out.resize(0x10);  // the header is 0x20 bytes, but its section table starts at 0x10
  out[0] = 'R';
  out[1] = 'W';
  out[2] = 'A';
  out[3] = 'V';
  out[4] = 0xFE;
  out[5] = 0xFF;
  out[6] = 0x01;
  out[7] = 0x02;
  out[0x0C] = 0x00;
  out[0x0D] = 0x20;
  out[0x0E] = 0x00;
  out[0x0F] = 0x02;
  append32(out, 0x20);
  append32(out, static_cast<std::uint32_t>(infoSize));
  append32(out, static_cast<std::uint32_t>(dataOffset));
  append32(out, static_cast<std::uint32_t>(dataSize));
  appendTag(out, "INFO");
  append32(out, static_cast<std::uint32_t>(infoSize));
  const std::size_t waveInfo = out.size();
  out.push_back(static_cast<std::uint8_t>(spec.encoding));
  out.push_back(spec.loops ? 1 : 0);
  out.push_back(1);  // channels
  out.push_back(0);  // sampleRate24 high byte
  append16(out, static_cast<std::uint16_t>(spec.sampleRate));
  out.push_back(0);  // dataLocationType
  out.push_back(0);
  append32(out, spec.loopStartNibbles);
  append32(out, spec.nibbles);
  append32(out, 0x1C);  // channel info table offset, relative to WaveInfo
  append32(out, 0);     // dataLocation
  append32(out, 0);     // reserved
  append32(out, 0x20);  // the single channel's ChannelInfo, relative to WaveInfo
  append32(out, 0);     // channelDataOffset
  const std::size_t adpcmFieldAt = out.size();
  append32(out, 0);            // adpcmInfoOffset (patched for ADPCM)
  append32(out, 0x01000000u);  // volume FL: 1.0 in 8.24 fixed point
  append32(out, 0x01000000u);
  append32(out, 0x01000000u);
  append32(out, 0x01000000u);
  append32(out, 0);  // reserved
  if (spec.encoding == WaveEncoding::Adpcm4) {
    patch32(out, adpcmFieldAt, static_cast<std::uint32_t>(out.size() - waveInfo));
    for (const std::int16_t coefficient : spec.coefficients) {
      append16(out, static_cast<std::uint16_t>(coefficient));
    }
    appendZeros(out, 0x10);  // gain, start state, yn1, yn2, loop state, loop yn1/yn2, pad
  }
  while (out.size() < 0x20 + infoSize) out.push_back(0);
  appendTag(out, "DATA");
  append32(out, static_cast<std::uint32_t>(dataSize));
  out.insert(out.end(), spec.payload.begin(), spec.payload.end());
  while (out.size() < 0x20 + infoSize + dataSize) out.push_back(0);
  patch32(out, 8, static_cast<std::uint32_t>(out.size()));
  return out;
}

// A whole RWAR around the given waves: header, TABL, then the wave-data section. The data section starts with
// its own 'DATA' header padded to 0x20, which is why the first wave's table offset is 0x20 (measured on MM9).
std::vector<std::uint8_t> buildRwar(const std::vector<WaveSpec>& specs) {
  std::vector<std::uint8_t> table;
  appendTag(table, "TABL");
  const std::size_t tableSizeAt = table.size();
  append32(table, 0);
  append32(table, static_cast<std::uint32_t>(specs.size()));
  const std::size_t entriesAt = table.size();
  table.resize(entriesAt + specs.size() * 12, 0);

  std::vector<std::uint8_t> bodies;
  appendTag(bodies, "DATA");
  const std::size_t bodiesSizeAt = bodies.size();
  append32(bodies, 0);
  while (bodies.size() % 0x20 != 0) bodies.push_back(0);
  for (std::size_t i = 0; i < specs.size(); ++i) {
    const std::vector<std::uint8_t> body = buildBrwav(specs[i]);
    const std::size_t entry = entriesAt + i * 12;
    table[entry] = 1;
    patch32(table, entry + 4, static_cast<std::uint32_t>(bodies.size()));
    patch32(table, entry + 8, static_cast<std::uint32_t>(body.size()));
    bodies.insert(bodies.end(), body.begin(), body.end());
    while (bodies.size() % 0x20 != 0) bodies.push_back(0);
  }
  patch32(bodies, bodiesSizeAt, static_cast<std::uint32_t>(bodies.size()));
  while (table.size() % 0x20 != 0) table.push_back(0);
  patch32(table, tableSizeAt, static_cast<std::uint32_t>(table.size()));

  std::vector<std::uint8_t> out;
  out.resize(0x10);  // the header is 0x20 bytes, but its section table starts at 0x10
  out[0] = 'R';
  out[1] = 'W';
  out[2] = 'A';
  out[3] = 'R';
  out[4] = 0xFE;
  out[5] = 0xFF;
  out[6] = 0x01;
  out[7] = 0x00;
  out[0x0C] = 0x00;
  out[0x0D] = 0x20;
  out[0x0E] = 0x00;
  out[0x0F] = 0x02;
  append32(out, 0x20);
  append32(out, static_cast<std::uint32_t>(table.size()));
  append32(out, static_cast<std::uint32_t>(0x20 + table.size()));
  append32(out, static_cast<std::uint32_t>(bodies.size()));
  out.insert(out.end(), table.begin(), table.end());
  out.insert(out.end(), bodies.begin(), bodies.end());
  patch32(out, 8, static_cast<std::uint32_t>(out.size()));
  return out;
}

void checkSyntheticWaves() {
  // Wave 0: PCM8, four samples 0x00 0x7F 0x80 0xFF, loop from sample 1, 32 kHz.
  WaveSpec pcm8;
  pcm8.encoding = WaveEncoding::Pcm8;
  pcm8.loops = true;
  pcm8.loopStartNibbles = 1;
  pcm8.nibbles = 4;
  pcm8.payload = {0x00, 0x7F, 0x80, 0xFF};
  pcm8.sampleRate = 32000;

  // Wave 1: PCM16 big-endian, two samples.
  WaveSpec pcm16;
  pcm16.encoding = WaveEncoding::Pcm16;
  pcm16.nibbles = 2;
  pcm16.payload = {0x12, 0x34, 0xFF, 0xFE};

  // Wave 2: ADPCM4, one 8-byte block. Predictor pair 1 = (2048, 0) so the predictor is exactly yn1; every data
  // nibble is +1 with scale exponent 1 (2 per step), so the fourteen samples are 2, 4, ... 28.
  WaveSpec adpcm;
  adpcm.encoding = WaveEncoding::Adpcm4;
  adpcm.nibbles = 16;  // one whole 16-nibble group -> 14 samples
  adpcm.coefficients = {0, 0, 2048, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  adpcm.payload = {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11};
  adpcm.loops = true;
  adpcm.loopStartNibbles = 0;

  const std::vector<std::uint8_t> archiveBytes = buildRwar({pcm8, pcm16, adpcm});
  const auto parsed = parseWaveArchive(archiveBytes);
  check(parsed.ok(), "synthetic wave archive parses");
  if (!parsed.ok()) {
    std::printf("      %s\n", parsed.error.detail.c_str());
    return;
  }
  const WaveArchive& archive = parsed.value;
  checkEq(archive.version, 0x0100, "archive version");
  checkEq(static_cast<long long>(archive.waves.size()), 3, "three waves");
  if (archive.waves.size() != 3) return;
  checkEq(static_cast<long long>(archive.waves[0].sampleCount), 4, "PCM8 sample count is `nibbles`");
  checkEq(static_cast<long long>(archive.waves[0].loopStart), 1, "PCM8 loop start in samples");
  checkEq(archive.waves[0].sampleRate, 32000, "PCM8 rate");
  checkEq(static_cast<long long>(archive.waves[1].sampleCount), 2, "PCM16 sample count is `nibbles`");
  checkEq(static_cast<long long>(archive.waves[2].sampleCount), 14, "ADPCM sample count is 14 per 16 nibbles");
  checkEq(static_cast<long long>(archive.waves[2].coefficients[2]), 2048, "ADPCM predictor pair 1 is read");

  const auto pcm8Out = decodeWave(archiveBytes, archive.waves[0]);
  check(pcm8Out.ok(), "PCM8 decodes");
  if (pcm8Out.ok()) {
    checkEq(static_cast<long long>(pcm8Out.value.samples.size()), 4, "PCM8 decodes four samples");
    checkEq(pcm8Out.value.samples[0], 0, "PCM8 0x00 -> 0");
    checkEq(pcm8Out.value.samples[1], 32512, "PCM8 0x7F -> 32512 (signed, << 8)");
    checkEq(pcm8Out.value.samples[2], -32768, "PCM8 0x80 -> -32768 (signed)");
    checkEq(pcm8Out.value.samples[3], -256, "PCM8 0xFF -> -256");
    checkEq(pcm8Out.value.peak, 32767, "PCM8 peak magnitude is clamped to 32767");
    check(pcm8Out.value.loops && pcm8Out.value.loopStart == 1, "PCM8 loop carried");
  }

  const auto pcm16Out = decodeWave(archiveBytes, archive.waves[1]);
  check(pcm16Out.ok(), "PCM16 decodes");
  if (pcm16Out.ok()) {
    checkEq(pcm16Out.value.samples[0], 0x1234, "PCM16 big-endian sample 0");
    checkEq(pcm16Out.value.samples[1], -2, "PCM16 big-endian sample 1");
  }

  const auto adpcmOut = decodeWave(archiveBytes, archive.waves[2]);
  check(adpcmOut.ok(), "ADPCM decodes");
  if (adpcmOut.ok()) {
    const auto& samples = adpcmOut.value.samples;
    checkEq(static_cast<long long>(samples.size()), 14, "ADPCM decodes fourteen samples from one 8-byte block");
    checkEq(samples[0], 2, "ADPCM sample 0 = nibble 1 * scale 2 + predictor 0");
    checkEq(samples[13], 28, "ADPCM sample 13 = 14 steps of 2 (history carried inside the block)");
  }

  // A header naming predictor pair 15 of an 8-pair book is refused by name.
  WaveSpec badAdpcm = adpcm;
  badAdpcm.payload = {0xF1, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11};
  const std::vector<std::uint8_t> badBytes = buildRwar({badAdpcm});
  const auto badArchive = parseWaveArchive(badBytes);
  check(badArchive.ok(), "the pair-15 archive itself parses");
  if (badArchive.ok()) {
    const auto badOut = decodeWave(badBytes, badArchive.value.waves[0]);
    check(badOut.error.code == Code::UnsupportedValue, "an ADPCM header naming pair 15 is refused by name");
  }

  check(parseWaveArchive(std::span<const std::uint8_t>()).error.code == Code::TooSmall,
        "an empty archive is TooSmall");
  std::vector<std::uint8_t> bad = archiveBytes;
  bad[0] = 'X';
  check(parseWaveArchive(bad).error.code == Code::BadSignature, "a wrong archive magic is BadSignature");
  bad = archiveBytes;
  bad[6] = 0x02;
  check(parseWaveArchive(bad).error.code == Code::UnsupportedVersion,
        "an unmeasured archive version is UnsupportedVersion");
  bad = archiveBytes;
  bad[0x0F] = 0x01;  // one section only: no TABL/wave pair
  check(parseWaveArchive(bad).error.code == Code::CorruptHeader, "a section count of one is CorruptHeader");
}

// ---------------------------------------------------------------- synthetic wave sound ---------------------

constexpr std::size_t kRwsdDataOffset = 0x20;
constexpr std::size_t kRwsdListBase = kRwsdDataOffset + 8;

std::vector<std::uint8_t> buildSyntheticWaveSound() {
  std::vector<std::uint8_t> doc;
  doc.resize(0x20);
  doc[0] = 'R';
  doc[1] = 'W';
  doc[2] = 'S';
  doc[3] = 'D';
  doc[4] = 0xFE;
  doc[5] = 0xFF;
  doc[6] = 0x01;
  doc[7] = 0x03;  // version 0x0103
  doc[0x0C] = 0x00;
  doc[0x0D] = 0x20;
  doc[0x0E] = 0x00;
  doc[0x0F] = 0x01;
  appendTag(doc, "DATA");
  append32(doc, 0);
  append32(doc, 2);  // two sounds
  const std::size_t entriesAt = doc.size();
  appendZeros(doc, 2 * 8);                 // the two list entries (patched)
  const std::size_t recordsAt = doc.size();
  appendZeros(doc, 0xA4 * 2);              // the two 0xA4-byte records (patched)

  const auto addSound = [&doc](std::size_t record, std::int32_t waveIndex, std::uint8_t originalKey,
                               std::uint8_t pan, std::uint8_t mainSend) {
    const std::size_t info = doc.size();
    append32(doc, 0x3F800000u);  // wave-sound pitch
    doc.push_back(pan);
    doc.push_back(0);  // surroundPan
    doc.push_back(0);  // fxSendA
    doc.push_back(0);  // fxSendB
    doc.push_back(0);  // fxSendC
    doc.push_back(mainSend);
    doc.push_back(0);
    doc.push_back(0);
    appendZeros(doc, 8);  // graphEnv ref
    appendZeros(doc, 8);  // randomizer ref
    append32(doc, 0);     // reserved

    const std::size_t tracks = doc.size();
    append32(doc, 1);
    appendZeros(doc, 8);  // one null track

    const std::size_t notes = doc.size();
    append32(doc, 1);
    const std::size_t noteRef = doc.size();
    appendZeros(doc, 8);
    const std::size_t note = doc.size();
    writeRuint(doc, noteRef, 1, note, kRwsdListBase);
    append32(doc, static_cast<std::uint32_t>(waveIndex));
    doc.push_back(127);  // attack
    doc.push_back(90);   // decay
    doc.push_back(70);   // sustain
    doc.push_back(40);   // release
    doc.push_back(0);    // hold
    appendZeros(doc, 3);  // padding
    doc.push_back(originalKey);
    doc.push_back(127);  // volume
    doc.push_back(64);   // pan
    doc.push_back(0);    // surroundPan
    append32(doc, 0x3F800000u);  // note pitch
    appendZeros(doc, 0x1C);      // lfo / graphEnv / randomizer / reserved

    writeRuint(doc, record, 0, info, kRwsdListBase);
    writeRuint(doc, record + 8, 0, tracks, kRwsdListBase);
    writeRuint(doc, record + 16, 0, notes, kRwsdListBase);
  };
  addSound(recordsAt, 3, 60, 64, 127);
  addSound(recordsAt + 0xA4, 7, 48, 32, 100);
  writeRuint(doc, entriesAt, 0, recordsAt, kRwsdListBase);
  writeRuint(doc, entriesAt + 8, 0, recordsAt + 0xA4, kRwsdListBase);

  patch32(doc, 8, static_cast<std::uint32_t>(doc.size()));
  patch32(doc, 0x10, static_cast<std::uint32_t>(kRwsdDataOffset));
  patch32(doc, 0x14, static_cast<std::uint32_t>(doc.size() - kRwsdDataOffset));
  patch32(doc, 0x24, static_cast<std::uint32_t>(doc.size() - kRwsdDataOffset));
  return doc;
}

void checkSyntheticWaveSound() {
  const std::vector<std::uint8_t> doc = buildSyntheticWaveSound();
  const auto parsed = parseWaveSound(doc);
  check(parsed.ok(), "synthetic wave-sound file parses");
  if (!parsed.ok()) {
    std::printf("      %s\n", parsed.error.detail.c_str());
    return;
  }
  checkEq(parsed.value.version, 0x0103, "wave-sound version");
  checkEq(static_cast<long long>(parsed.value.sounds.size()), 2, "two sounds");
  if (parsed.value.sounds.size() != 2) return;
  const auto& first = parsed.value.sounds[0];
  checkEq(first.mainSend, 127, "sound 0 main send");
  checkEq(first.pan, 64, "sound 0 pan");
  checkEq(static_cast<long long>(first.notes.size()), 1, "one note per sound");
  if (!first.notes.empty()) {
    checkEq(first.notes[0].waveIndex, 3, "sound 0 plays wave 3");
    checkEq(first.notes[0].originalKey, 60, "sound 0 note original key");
    checkEq(first.notes[0].attack, 127, "sound 0 note attack");
    checkEq(first.notes[0].release, 40, "sound 0 note release");
    checkEq(first.notes[0].volume, 127, "sound 0 note volume");
  }
  const auto& second = parsed.value.sounds[1];
  checkEq(second.mainSend, 100, "sound 1 main send");
  checkEq(static_cast<long long>(second.notes.size()), 1, "sound 1 note count");
  if (!second.notes.empty()) checkEq(second.notes[0].waveIndex, 7, "sound 1 plays wave 7");

  std::vector<std::uint8_t> bad = doc;
  bad[0] = 'X';
  check(parseWaveSound(bad).error.code == Code::BadSignature, "a wrong wave-sound magic is BadSignature");
  bad = doc;
  bad[6] = 0x01;
  bad[7] = 0x00;
  check(parseWaveSound(bad).error.code == Code::UnsupportedVersion,
        "an unmeasured wave-sound version is UnsupportedVersion");
  check(parseWaveSound(std::span<const std::uint8_t>()).error.code == Code::TooSmall,
        "an empty wave-sound file is TooSmall");
}

// ---------------------------------------------------------------- WAV writer + material --------------------

void checkWavWriter() {
  const std::array<std::int16_t, 3> samples{0, 1000, -1000};
  const std::vector<std::uint8_t> wav = encodeWav16Mono(samples, 32000);
  checkEq(static_cast<long long>(wav.size()), 44 + 6, "a three-sample WAV is 50 bytes");
  check(std::memcmp(wav.data(), "RIFF", 4) == 0, "WAV starts with RIFF");
  check(std::memcmp(wav.data() + 8, "WAVE", 4) == 0, "WAV names WAVE");
  check(std::memcmp(wav.data() + 36, "data", 4) == 0, "WAV has a data chunk");
  checkEq(wav[24], 32000 & 0xFF, "WAV rate low byte");
  checkEq(wav[25], (32000 >> 8) & 0xFF, "WAV rate high byte");
  checkEq(wav[44] | (wav[45] << 8), 0, "WAV sample 0");
  checkEq(wav[46] | (wav[47] << 8), 1000, "WAV sample 1");
  checkEq(static_cast<long long>(static_cast<std::int16_t>(wav[48] | (wav[49] << 8))), -1000, "WAV sample 2");
}

void checkSyntheticMaterial() {
  const std::vector<std::uint8_t> bankBytes = buildSyntheticBank();
  const auto bank = parseBank(bankBytes);
  check(bank.ok(), "synthetic bank parses for material");
  std::vector<WaveSpec> specs;
  for (int i = 0; i < 21; ++i) {
    WaveSpec spec;
    spec.encoding = WaveEncoding::Pcm8;
    spec.nibbles = 8;
    spec.payload.assign(8, static_cast<std::uint8_t>(i));
    specs.push_back(spec);
  }
  const std::vector<std::uint8_t> archiveBytes = buildRwar(specs);
  const auto archive = parseWaveArchive(archiveBytes);
  check(archive.ok(), "the material wave archive parses");
  if (!bank.ok() || !archive.ok()) return;
  const auto material = buildHubMaterial(bank.value, archive.value, archiveBytes, 7, "RWAR_004");
  check(material.ok(), "hub material builds");
  if (!material.ok()) {
    std::printf("      %s\n", material.error.detail.c_str());
    return;
  }
  checkEq(static_cast<long long>(material.value.samples.size()), 5, "five distinct samples materialized");
  checkEq(static_cast<long long>(material.value.instruments.size()), 3, "three instruments materialized");
  const akseq::codec::wii::WiiHubSample* wave0Sample = nullptr;
  for (const auto& sample : material.value.samples) {
    if (sample.id == "wii:7:RWAR_004#0") wave0Sample = &sample;
  }
  check(wave0Sample != nullptr, "the wave-0 sample id is namespaced by bank and archive");
  if (wave0Sample != nullptr) {
    check(wave0Sample->encoding == std::string(waveEncodingName(WaveEncoding::Pcm8)),
          "sample keeps its source encoding");
    checkEq(wave0Sample->encodedBytes, 24, "sample carries its stored (0x20-aligned) payload bytes");
    checkEq(static_cast<long long>(wave0Sample->frames.size()), 24, "sample frames are copied verbatim");
  }
  for (const auto& instrument : material.value.instruments) {
    if (instrument.program == 1) {
      checkEq(static_cast<long long>(instrument.regions.size()), 2, "program 1 has two key regions");
      if (instrument.regions.size() == 2) {
        checkEq(instrument.regions[0].lowKey, 0, "program 1 region 0 low key");
        checkEq(instrument.regions[0].highKey, 47, "program 1 region 0 high key");
        checkEq(instrument.regions[1].lowKey, 48, "program 1 region 1 low key");
        checkEq(instrument.regions[1].highKey, 127, "program 1 region 1 high key");
        checkEq(instrument.regions[1].originalKey, 60, "program 1 region 1 original key");
      }
    }
    if (instrument.program == 0) {
      check(instrument.percussion, "program 0 is the percussion instrument");
      checkEq(static_cast<long long>(instrument.regions.size()), 2, "the drum kit has one region per key");
    }
  }
}

// ---------------------------------------------------------------- fixtures ---------------------------------

std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The oracle WAVs are 16-bit mono PCM; return the frames (empty when the file is not one).
std::vector<std::int16_t> readWav16Mono(const std::filesystem::path& path, std::uint32_t* rate) {
  const std::vector<std::uint8_t> bytes = readFile(path);
  if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
      std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
    return {};
  }
  const auto read16 = [&bytes](std::size_t o) {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[o]) |
                                      (static_cast<std::uint16_t>(bytes[o + 1]) << 8));
  };
  const auto read32 = [&bytes](std::size_t o) {
    return static_cast<std::uint32_t>(bytes[o]) | (static_cast<std::uint32_t>(bytes[o + 1]) << 8) |
           (static_cast<std::uint32_t>(bytes[o + 2]) << 16) | (static_cast<std::uint32_t>(bytes[o + 3]) << 24);
  };
  std::size_t at = 12;
  std::uint32_t sampleRate = 0;
  std::uint16_t channels = 0;
  std::uint16_t bits = 0;
  std::size_t dataAt = 0;
  std::size_t dataSize = 0;
  while (at + 8 <= bytes.size()) {
    const std::size_t size = read32(at + 4);
    if (std::memcmp(bytes.data() + at, "fmt ", 4) == 0 && at + 24 <= bytes.size()) {
      channels = read16(at + 10);
      sampleRate = read32(at + 12);
      bits = read16(at + 22);
    } else if (std::memcmp(bytes.data() + at, "data", 4) == 0) {
      dataAt = at + 8;
      dataSize = size;
      break;
    }
    at += 8 + size + (size & 1u);
  }
  if (rate != nullptr) *rate = sampleRate;
  if (channels != 1 || bits != 16 || dataAt == 0 || dataAt + dataSize > bytes.size()) return {};
  std::vector<std::int16_t> frames(dataSize / 2);
  for (std::size_t i = 0; i < frames.size(); ++i) {
    frames[i] = static_cast<std::int16_t>(read16(dataAt + i * 2));
  }
  return frames;
}

const Wave* findWave(const WaveArchive& archive, int index) {
  for (const Wave& wave : archive.waves) {
    if (wave.index == index) return &wave;
  }
  return nullptr;
}

// A minimal SF2 reader: the oracle SF2s are machine-generated exports of this same bank ("Instr bnk0 num<N>"
// presets and "Sample_NNNN" headers), so their tables corroborate the bank's program slots and every wave's
// rate/frame/root-key numbers without decoding a single sample.
struct Sf2Sample {
  std::string name;
  std::uint32_t frames = 0;
  std::uint32_t rate = 0;
  int originalKey = 0;
};

struct RiffBody {
  std::size_t offset = 0;
  std::size_t size = 0;
};

std::uint32_t le32(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  return static_cast<std::uint32_t>(bytes[at]) | (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) | (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

// The body of the first chunk tagged `tag` in [begin, end); {0,0} when absent.
RiffBody findChunk(const std::vector<std::uint8_t>& bytes, const char* tag, std::size_t begin, std::size_t end) {
  std::size_t at = begin;
  while (at + 8 <= end) {
    const std::size_t size = le32(bytes, at + 4);
    if (at + 8 + size > bytes.size()) break;
    if (std::memcmp(bytes.data() + at, tag, 4) == 0) return {at + 8, size};
    at += 8 + size + (size & 1u);
  }
  return {};
}

// The body of the first LIST whose form is `form` in [begin, end); {0,0} when absent.
RiffBody findList(const std::vector<std::uint8_t>& bytes, const char* form, std::size_t begin, std::size_t end) {
  std::size_t at = begin;
  while (at + 12 <= end) {
    const std::size_t size = le32(bytes, at + 4);
    if (at + 8 + size > bytes.size()) break;
    if (std::memcmp(bytes.data() + at, "LIST", 4) == 0 && size >= 4 &&
        std::memcmp(bytes.data() + at + 8, form, 4) == 0) {
      return {at + 12, size - 4};
    }
    at += 8 + size + (size & 1u);
  }
  return {};
}

// Read an SF2's preset count and sample headers (the terminal record of each table has an empty name).
bool readSf2(const std::vector<std::uint8_t>& bytes, int* presetCount, std::vector<Sf2Sample>* samples) {
  if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
      std::memcmp(bytes.data() + 8, "sfbk", 4) != 0) {
    return false;
  }
  const RiffBody pdta = findList(bytes, "pdta", 12, bytes.size());
  if (pdta.size == 0) return false;
  const RiffBody phdr = findChunk(bytes, "phdr", pdta.offset, pdta.offset + pdta.size);
  const RiffBody shdr = findChunk(bytes, "shdr", pdta.offset, pdta.offset + pdta.size);
  if (phdr.size == 0 || shdr.size == 0) return false;
  *presetCount = 0;
  for (std::size_t i = 0; i + 38 <= phdr.size; i += 38) {
    if (bytes[phdr.offset + i] != 0) ++*presetCount;
  }
  samples->clear();
  for (std::size_t i = 0; i + 46 <= shdr.size; i += 46) {
    const std::size_t base = shdr.offset + i;
    if (bytes[base] == 0) continue;
    Sf2Sample sample;
    std::size_t nameLength = 0;
    while (nameLength < 20 && bytes[base + nameLength] != 0) ++nameLength;
    sample.name.assign(reinterpret_cast<const char*>(bytes.data() + base), nameLength);
    const std::uint32_t start = le32(bytes, base + 20);
    const std::uint32_t end = le32(bytes, base + 24);
    sample.frames = end > start ? end - start : 0;
    sample.rate = le32(bytes, base + 36);
    sample.originalKey = bytes[base + 40];
    samples->push_back(std::move(sample));
  }
  return !samples->empty();
}

void checkFixtures(const std::filesystem::path& bankDir, const std::filesystem::path& oracleDir) {
  // ---- the bank ----
  const std::vector<std::uint8_t> bankBytes = readFile(bankDir / "RBNK_000.rbnk");
  check(!bankBytes.empty(), "the fixture bank RBNK_000.rbnk was read");
  if (bankBytes.empty()) return;
  const auto bank = parseBank(bankBytes);
  check(bank.ok(), "the fixture bank parses");
  if (!bank.ok()) {
    std::printf("      %s\n", bank.error.detail.c_str());
    return;
  }
  std::printf("  bank: version 0x%04x, %d slots, %zu programs, drum program %d, %zu wave indices\n",
              bank.value.version, bank.value.listCount, bank.value.programs.size(), bank.value.drumProgram,
              bank.value.usedWaveIndices.size());
  checkEq(bank.value.version, 0x0102, "MM9 bank version 0x0102");
  checkEq(bank.value.listCount, 128, "MM9 bank list has 128 program slots");
  checkEq(static_cast<long long>(bank.value.programs.size()), 19, "MM9 bank has 19 program slots with content");
  checkEq(bank.value.drumProgram, 0, "MM9's drum kit is program 0");
  checkEq(static_cast<long long>(bank.value.usedWaveIndices.size()), 72, "the bank references 72 distinct waves");
  if (bank.value.usedWaveIndices.size() == 72) {
    checkEq(bank.value.usedWaveIndices.front(), 0, "wave 0 is the first referenced wave");
    checkEq(bank.value.usedWaveIndices.back(), 71, "wave 71 is the last referenced wave");
  }
  const auto& drumProgram = bank.value.programs[0];
  checkEq(static_cast<long long>(drumProgram.regions.size()), 128, "the drum kit has 128 key slots");
  if (drumProgram.regions.size() == 128) {
    checkEq(drumProgram.regions[0].keyHigh, 0, "drum slot 0 is key 0");
    checkEq(drumProgram.regions[127].keyHigh, 127, "drum slot 127 is key 127");
    checkEq(drumProgram.regions[24].param.waveIndex, 8, "drum key 24 plays wave 8");
    checkEq(drumProgram.regions[36].param.waveIndex, 19, "drum key 36 plays wave 19 (the oracle's Sample_0019)");
  }
  const auto* program1Low = instrumentForProgramKey(bank.value, 1, 0);
  const auto* program1High = instrumentForProgramKey(bank.value, 1, 48);
  check(program1Low != nullptr && program1Low->waveIndex == 0 && program1Low->originalKey == 36,
        "program 1 low range is wave 0 at original key 36");
  check(program1High != nullptr && program1High->waveIndex == 1 && program1High->originalKey == 60,
        "program 1 high range is wave 1 at original key 60");
  // Programs 56, 80, 81 and 127 are the bank's other slots; the oracle MIDI set (0..14) never selects them.
  int extraPrograms = 0;
  for (const auto& program : bank.value.programs) {
    if (program.program > 15) ++extraPrograms;
  }
  checkEq(extraPrograms, 4, "four program slots above 15 exist (56, 80, 81, 127)");

  // ---- the wave archive ----
  const std::vector<std::uint8_t> archiveBytes = readFile(bankDir / "RWAR_004.rwar");
  check(!archiveBytes.empty(), "the fixture archive RWAR_004.rwar was read");
  if (archiveBytes.empty()) return;
  const auto archive = parseWaveArchive(archiveBytes);
  check(archive.ok(), "the fixture wave archive parses");
  if (!archive.ok()) {
    std::printf("      %s\n", archive.error.detail.c_str());
    return;
  }
  checkEq(static_cast<long long>(archive.value.waves.size()), 72,
          "RWAR_004 holds 72 waves — exactly the bank's wave-index range");
  std::size_t pcm8 = 0;
  std::size_t adpcm = 0;
  std::size_t looped = 0;
  std::uint64_t totalSamples = 0;
  for (const Wave& wave : archive.value.waves) {
    if (wave.encoding == WaveEncoding::Pcm8) ++pcm8;
    if (wave.encoding == WaveEncoding::Adpcm4) ++adpcm;
    if (wave.loops) ++looped;
    totalSamples += wave.sampleCount;
  }
  std::printf("  archive: %zu waves (%zu PCM8, %zu ADPCM4, %zu looped), %llu samples stored\n",
              archive.value.waves.size(), pcm8, adpcm, looped,
              static_cast<unsigned long long>(totalSamples));
  checkEq(static_cast<long long>(pcm8), 70, "70 waves are PCM8");
  checkEq(static_cast<long long>(adpcm), 2, "2 waves are ADPCM4");
  checkEq(static_cast<long long>(looped), 8, "8 waves are looped (waves 0..7, the melodic pulses)");
  const Wave* wave19 = findWave(archive.value, 19);
  check(wave19 != nullptr, "wave 19 exists");
  if (wave19 != nullptr) {
    checkEq(wave19->sampleRate, 44100, "wave 19 is 44.1 kHz");
    checkEq(static_cast<long long>(wave19->sampleCount), 17235, "wave 19 holds 17,235 samples (Sample_0019)");
  }
  const Wave* wave0 = findWave(archive.value, 0);
  check(wave0 != nullptr, "wave 0 exists");
  if (wave0 != nullptr) {
    checkEq(wave0->sampleRate, 48000, "wave 0 is 48 kHz");
    check(wave0->loops && wave0->loopStart == 43, "wave 0 loops from sample 43");
  }
  const Wave* wave6 = findWave(archive.value, 6);
  const Wave* wave7 = findWave(archive.value, 7);
  check(wave6 != nullptr && wave6->sampleCount == 503, "ADPCM wave 6 holds 503 samples");
  check(wave7 != nullptr && wave7->sampleCount == 127, "ADPCM wave 7 holds 127 samples");

  // ---- the decoded waves against the WAV oracle ----
  struct Pair {
    int wave;
    const char* file;
  };
  const std::array<Pair, 8> pairs{{{1, "Sample_0001.wav"},
                                   {19, "Sample_0019.wav"},
                                   {36, "Sample_0036.wav"},
                                   {37, "Sample_0037.wav"},
                                   {38, "Sample_0038.wav"},
                                   {39, "Sample_0039.wav"},
                                   {40, "Sample_0040.wav"},
                                   {41, "Sample_0041.wav"}}};
  int matched = 0;
  for (const Pair& pair : pairs) {
    std::uint32_t wavRate = 0;
    const std::vector<std::int16_t> oracle = readWav16Mono(oracleDir / pair.file, &wavRate);
    if (oracle.empty()) {
      std::printf("  oracle %s not readable — skipped\n", pair.file);
      continue;
    }
    const Wave* wave = findWave(archive.value, pair.wave);
    check(wave != nullptr, "the oracle's wave index exists in the archive");
    if (wave == nullptr) continue;
    const auto decoded = decodeWave(archiveBytes, *wave);
    check(decoded.ok(), "the oracle-matched wave decodes");
    if (!decoded.ok()) continue;
    checkEq(wave->sampleRate, wavRate, "the wave's rate equals the oracle WAV's rate");
    checkEq(static_cast<long long>(decoded.value.samples.size()), static_cast<long long>(oracle.size()),
            "the wave's sample count equals the oracle WAV's frame count");
    if (decoded.value.samples.size() != oracle.size()) continue;
    double sumSquares = 0.0;
    std::size_t differ = 0;
    for (std::size_t i = 0; i < oracle.size(); ++i) {
      const double delta = static_cast<double>(decoded.value.samples[i]) - static_cast<double>(oracle[i]);
      sumSquares += delta * delta;
      if (delta != 0.0) ++differ;
    }
    const double rms = std::sqrt(sumSquares / static_cast<double>(oracle.size()));
    if (differ == 0) ++matched;
    std::printf("  oracle %s (wave %d): %zu frames at %u Hz, %zu differing sample(s), rms error %.3f, "
                "peak %d, rms %.0f\n",
                pair.file, pair.wave, oracle.size(), wavRate, differ, rms,
                static_cast<int>(decoded.value.peak), decoded.value.rms);
  }
  checkEq(matched, 8, "all eight oracle WAVs match the decoded PCM sample for sample");

  // ---- the SF2 oracle: a machine-generated export of the SAME bank ----
  // Its INAM ("SynthFile") and the identical file size across songs are what made it look generic, but its
  // content is this bank: 19 presets named "Instr bnk0 num<N>" for the bank's 19 program slots, and one
  // "Sample_NNNN" header per wave carrying that wave's frame count, rate and root key.
  int sf2Presets = 0;
  std::vector<Sf2Sample> sf2Samples;
  if (readSf2(readFile(oracleDir / "SEQ_BOSS_S1.sf2"), &sf2Presets, &sf2Samples)) {
    std::printf("  SF2 oracle: %d presets, %zu sample headers\n", sf2Presets, sf2Samples.size());
    checkEq(sf2Presets, 19, "the SF2 oracle has one preset per program slot with content");
    checkEq(static_cast<long long>(sf2Samples.size()), 72, "the SF2 oracle has one sample header per wave");
    std::size_t frameMatches = 0;
    std::size_t rateMatches = 0;
    std::size_t keyMatches = 0;
    for (const Sf2Sample& sample : sf2Samples) {
      // "Sample_NNNN" names the wave index.
      if (sample.name.size() < 8 || sample.name.compare(0, 7, "Sample_") != 0) continue;
      const int index = std::atoi(sample.name.c_str() + 7);
      const Wave* wave = findWave(archive.value, index);
      if (wave == nullptr) continue;
      if (sample.frames == wave->sampleCount) ++frameMatches;
      if (sample.rate == wave->sampleRate) ++rateMatches;
      // The SF2's per-sample root key must be one the bank's InstParams use for that wave.
      bool keyUsed = false;
      for (const auto& program : bank.value.programs) {
        for (const auto& region : program.regions) {
          if (region.kind == akseq::codec::wii::RbnkNodeKind::InstParam &&
              region.param.waveIndex == index && region.param.originalKey == sample.originalKey) {
            keyUsed = true;
          }
        }
      }
      if (keyUsed) ++keyMatches;
    }
    std::printf("  SF2 vs decoded waves: %zu/%zu frame counts, %zu rates, %zu root keys agree\n", frameMatches,
                archive.value.waves.size(), rateMatches, keyMatches);
    checkEq(static_cast<long long>(frameMatches), 72, "every SF2 sample header's frame count matches our decode");
    checkEq(static_cast<long long>(rateMatches), 72, "every SF2 sample header's rate matches our decode");
    checkEq(static_cast<long long>(keyMatches), 72, "every SF2 sample header's root key matches a bank InstParam");
  } else {
    std::printf("  SF2 oracle SEQ_BOSS_S1.sf2 not readable — its cross-check skipped\n");
  }

  // The two ADPCM waves self-validate: the ADPCMInfo's loop history must be the decoder's own state.
  for (const int index : {6, 7}) {
    const Wave* wave = findWave(archive.value, index);
    check(wave != nullptr, "the ADPCM wave exists");
    if (wave == nullptr) continue;
    const auto decoded = decodeWave(archiveBytes, *wave);
    check(decoded.ok(), "the ADPCM wave decodes");
    if (!decoded.ok()) continue;
    const bool loopFits = wave->loopStart >= 2 && wave->loopStart <= decoded.value.samples.size() &&
                          decoded.value.samples[wave->loopStart - 1] == wave->adpcmLoopYn1 &&
                          decoded.value.samples[wave->loopStart - 2] == wave->adpcmLoopYn2;
    check(loopFits, "the ADPCM loop history equals the decoded samples at the loop point");
    std::printf("  ADPCM wave %d: %u samples, loop %u, decoded (%d, %d), stored loop history (%d, %d)\n", index,
                wave->sampleCount, wave->loopStart, decoded.value.samples[wave->loopStart - 2],
                decoded.value.samples[wave->loopStart - 1], wave->adpcmLoopYn2, wave->adpcmLoopYn1);
  }

  // The melodic instruments are pulse waves: waves 0..5 are bimodal PCM8 (an NES-style bank, not a sampler).
  for (const int index : {0, 1, 2, 3, 4, 5}) {
    const Wave* wave = findWave(archive.value, index);
    if (wave == nullptr) continue;
    const auto decoded = decodeWave(archiveBytes, *wave);
    if (!decoded.ok()) continue;
    std::vector<std::int16_t> levels;
    for (const std::int16_t sample : decoded.value.samples) {
      bool seen = false;
      for (const std::int16_t level : levels) {
        if (level == sample) {
          seen = true;
          break;
        }
      }
      if (!seen) levels.push_back(sample);
    }
    // Count the leading level's share of the wave (the pulse duty).
    std::size_t same = 0;
    for (const std::int16_t sample : decoded.value.samples) {
      if (sample == decoded.value.samples[0]) ++same;
    }
    std::printf("  wave %d: %u samples at %u Hz, %zu distinct level(s), first level %.1f%% of the wave\n", index,
                wave->sampleCount, wave->sampleRate, levels.size(),
                100.0 * static_cast<double>(same) / static_cast<double>(decoded.value.samples.size()));
    check(levels.size() == 2, "the melodic wave is a two-level (pulse) wave");
  }

  // ---- the wave-sound file ----
  const std::vector<std::uint8_t> rwsdBytes = readFile(bankDir / "RWSD_000.rwsd");
  check(!rwsdBytes.empty(), "the fixture wave-sound file RWSD_000.rwsd was read");
  if (!rwsdBytes.empty()) {
    const auto rwsd = parseWaveSound(rwsdBytes);
    check(rwsd.ok(), "the fixture wave-sound file parses");
    if (rwsd.ok()) {
      checkEq(static_cast<long long>(rwsd.value.sounds.size()), 20,
              "RWSD_000 holds 20 wave sounds, matching RWAR_000's 20 waves");
      int oneNote = 0;
      for (std::size_t i = 0; i < rwsd.value.sounds.size(); ++i) {
        const auto& sound = rwsd.value.sounds[i];
        if (sound.notes.size() == 1 && sound.notes[0].waveIndex == static_cast<int>(i) &&
            sound.notes[0].originalKey == 60 && sound.notes[0].volume == 127 && sound.mainSend == 127) {
          ++oneNote;
        }
      }
      checkEq(oneNote, 20, "every MM9 wave sound is one note playing wave i at original key 60");
      std::printf("  wave sounds: %zu in RWSD_000, mainSend %u\n", rwsd.value.sounds.size(),
                  static_cast<unsigned>(rwsd.value.sounds[0].mainSend));
    }
  }

  // ---- the hub material ----
  const auto material = buildHubMaterial(bank.value, archive.value, archiveBytes, 0, "RWAR_004");
  check(material.ok(), "the MM9 hub material builds");
  if (material.ok()) {
    std::size_t encoded = 0;
    for (const auto& sample : material.value.samples) encoded += sample.encodedBytes;
    std::printf("  material: %zu samples (%zu bytes of source frames), %zu instruments, %zu report line(s)\n",
                material.value.samples.size(), encoded, material.value.instruments.size(),
                material.value.notProjected.size());
    checkEq(static_cast<long long>(material.value.samples.size()), 72, "one material sample per bank wave");
    checkEq(static_cast<long long>(material.value.instruments.size()), 19, "19 material instruments");
    bool sawAdpcm = false;
    for (const auto& sample : material.value.samples) {
      if (sample.encoding == "adpcm4") sawAdpcm = true;
      check(!sample.frames.empty(), "every material sample carries frames");
    }
    std::size_t drumRegions = 0;
    for (const auto& instrument : material.value.instruments) {
      if (instrument.program == 0) drumRegions = instrument.regions.size();
    }
    check(sawAdpcm, "the material keeps the two ADPCM waves in their source encoding");
    checkEq(static_cast<long long>(drumRegions), 128, "the drum kit material has 128 key regions");
    check(!material.value.notProjected.empty(), "the material names what it does not project");
  }
}

}  // namespace

int main() {
  checkSyntheticBank();
  checkSyntheticWaves();
  checkSyntheticWaveSound();
  checkWavWriter();
  checkSyntheticMaterial();

  if (failures != 0) {
    std::printf("%d FAILURE(S) in the synthetic section\n", failures);
    return 1;
  }
  std::printf("synthetic section passed\n");

  const char* bankDirEnv = std::getenv("AKSEQ_MM9_BANK_DIR");
  const char* oracleDirEnv = std::getenv("AKSEQ_MM9_ORACLE_DIR");
  if (bankDirEnv == nullptr || oracleDirEnv == nullptr || *bankDirEnv == '\0' || *oracleDirEnv == '\0') {
    std::printf("SKIP  set AKSEQ_MM9_BANK_DIR (the extracted BRSAR bodies, scratch/mm9/brsar) and "
                "AKSEQ_MM9_ORACLE_DIR (the user's WAV oracle folder) to run the fixture checks\n");
    return 3;
  }
  checkFixtures(std::filesystem::path(bankDirEnv), std::filesystem::path(oracleDirEnv));
  if (failures != 0) {
    std::printf("%d FAILURE(S)\n", failures);
    return 1;
  }
  std::printf("all checks passed\n");
  return 0;
}

