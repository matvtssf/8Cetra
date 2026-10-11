// Known-answer test for the NES import's driver registry (docs/40 Phase 1's first deliverable).
//
// The registry (nes_drivers.h) is a TABLE OF ADDRESSES, and a table of addresses is exactly the
// kind of data that is edited without being re-read. This test is the D10 gate for it: every number
// the table states is checked against the thing that actually owns it —
//
//   1. the DECODER accessors (`ff1TempoLengths`, `ff2Durations`, `ff3Durations`, `ff1NoteFreqs`,
//      `ff3NoteFreqs`, `ff3NoiseKeys`, `ff1EnvSpeeds`, `ff1EnvPatterns`), so the table and the code
//      that walks the data cannot drift apart;
//   2. the DECODERS' own constants (`kFf1ChannelCount`, `kFf2TrackTableCpu`, `kFf3ChannelCount`, …),
//      so a channel-count change is a test failure rather than a silent disagreement;
//   3. the DOCUMENTS' quoted file offsets (docs/36 §2.1/§4, docs/37 §1.1, docs/38 §0/§1.1), which is
//      what makes `nesRomOffset` a checked conversion rather than arithmetic on faith.
//
// Fixture-free: it reads only what the source tree already carries.

#include "akseq/codec/nes/nes_drivers.h"

#include "akseq/codec/nes/nes_ff1.h"
#include "akseq/codec/nes/nes_ff2.h"
#include "akseq/codec/nes/nes_ff3.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

using akseq::codec::nes::kNesDrivers;
using akseq::codec::nes::kNesFf3TrackTables;
using akseq::codec::nes::kNesNtscFramesPerSecond;
using akseq::codec::nes::nesDriverById;
using akseq::codec::nes::nesDriverCount;
using akseq::codec::nes::NesDriverRom;
using akseq::codec::nes::NesTickLaw;
using akseq::codec::nes::nesRomOffset;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %lld, expected %lld)\n", message.c_str(), actual, expected);
  }
}

void checkAddr(std::uint32_t actual, std::uint32_t expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual $%05X, expected $%05X)\n", message.c_str(), actual, expected);
  }
}

// The three rows, fetched by id so a rename is a failure here rather than a null dereference.
const NesDriverRom& ff1() { return *nesDriverById("ff1"); }
const NesDriverRom& ff2() { return *nesDriverById("ff2"); }
const NesDriverRom& ff3() { return *nesDriverById("ff3"); }

void lookupTests() {
  std::printf(" lookup\n");
  checkEq(nesDriverCount(), 3, "the registry is FF1, FF2 and FF3");
  check(nesDriverById("ff1") != nullptr, "ff1 resolves");
  check(nesDriverById("ff2") != nullptr, "ff2 resolves");
  check(nesDriverById("ff3") != nullptr, "ff3 resolves");
  check(nesDriverById("ff4") == nullptr, "an unknown id resolves to null, never to a default");
  check(ff1().doc == "docs/36", "FF1's addresses are owned by docs/36");
  check(ff2().doc == "docs/37", "FF2's by docs/37");
  check(ff3().doc == "docs/38", "FF3's by docs/38");
  for (const NesDriverRom& driver : kNesDrivers) {
    check(driver.title.substr(0, 7) == "driver.", "every title is a catalogue key");
  }
}

void voiceTests() {
  std::printf(" voices\n");
  checkEq(ff1().channelCount, akseq::codec::nes::kFf1ChannelCount, "FF1's channel count matches its decoder");
  checkEq(ff2().channelCount, akseq::codec::nes::kFf2ChannelCount, "FF2's matches its decoder");
  checkEq(ff3().channelCount, akseq::codec::nes::kFf3ChannelCount, "FF3's matches its decoder");
  checkEq(ff1().channelCount, 3, "FF1 has square 1, square 2 and triangle");
  checkEq(ff3().channelCount, 5, "FF3 adds noise and the kick");
  check(!ff1().hasNoiseChannel && !ff1().hasKickChannel, "FF1 has neither noise nor kick");
  check(!ff2().hasNoiseChannel && !ff2().hasKickChannel, "FF2 has neither (docs/37 §1)");
  check(ff3().hasNoiseChannel && ff3().hasKickChannel, "FF3 has both (docs/38 §1)");
  for (const NesDriverRom& driver : kNesDrivers) {
    checkEq(driver.headerWords, driver.channelCount, "a header has one word per channel");
  }
}

void addressTests() {
  std::printf(" addressing\n");
  for (const NesDriverRom& driver : kNesDrivers) {
    checkEq(driver.windowBase, 0x8000, "every engine bank is mapped at $8000");
    checkEq(driver.windowEnd - driver.windowBase, 0x4000, "and the window is 16 KB");
  }
  checkEq(ff1().engineBank, 0x0D, "FF1's engine lives in bank $0D (docs/36 §1)");
  checkEq(ff2().engineBank, 0x0D, "FF2's engine lives in bank $0D (docs/37 §1)");
  checkEq(ff3().engineBank, 0x36, "FF3's engine lives in bank $36 (docs/38 §0)");

  // THE DOCUMENTS' OWN FILE OFFSETS. These four numbers are quoted in the docs beside the CPU
  // addresses, so this checks the registry's `engineBankRomOffset` against prose instead of against
  // itself.
  checkAddr(nesRomOffset(ff1(), 0x8000), 0x34010, "FF1's lut_ScoreData is at file $34010 (docs/36 §2.1)");
  checkAddr(nesRomOffset(ff1(), 0xB359), 0x37369, "FF1's lut_NoteLengths is at file $37369 (docs/36 §3)");
  checkAddr(nesRomOffset(ff1(), 0xB3C9), 0x373D9, "FF1's lut_EnvPatterns is at file $373D9 (docs/36 §4)");
  checkAddr(nesRomOffset(ff2(), 0x9E0D), 0x35E1D, "FF2's track table is at file $35E1D (docs/37 §1.1)");
  checkAddr(nesRomOffset(ff3(), 0x872D), 0x6C73D, "FF3's frequency table is at file $6C73D (docs/38 §0)");
  checkAddr(nesRomOffset(ff3(), 0x8805), 0x6C815, "FF3's length table is at file $6C815");

  // The FF3 music banks, whose tables are NOT in the engine bank. The ROM offset of each table is
  // its bank's file base plus its offset inside the bank — and WHICH WINDOW the address is in
  // matters: bank $36's table is at $8C77, so it is $8000-window relative, the other four are
  // $A000-window relative. That is the same `& $1FFF` fact docs/38 §1.1's correction records.
  struct Expect {
    std::uint8_t bank;
    std::uint32_t tableRomOffset;
    int entries;
    std::uint16_t firstHeaderRow;
  };
  const Expect expected[] = {
      {0x37, 0x6E010, 25, 0xA032},
      {0x38, 0x70010, 18, 0xA024},
      {0x36, 0x6CC87, 12, 0x8C8F},  // bank $36, not $39: docs/38 §1.1's correction
      {0x39, 0x733BE, 4, 0xB3B6},
      {0x09, 0x13410, 6, 0xB40C},
  };
  int trackTotal = 0;
  for (std::size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
    const auto& table = kNesFf3TrackTables[i];
    checkEq(table.bank, expected[i].bank, "FF3 segment bank matches docs/38 §1.1");
    const std::uint16_t tableWindowBase = table.tableAddress < 0xA000 ? 0x8000 : 0xA000;
    checkAddr(table.bankRomOffset + (table.tableAddress - tableWindowBase),
              expected[i].tableRomOffset,
              "FF3 segment table ROM offset matches the doc's bank file base");
    checkEq(table.entries, expected[i].entries, "FF3 segment entry count");
    checkEq(table.firstHeaderRow, expected[i].firstHeaderRow, "FF3 segment first header row");
    checkEq(table.firstHeaderRow, static_cast<long long>(table.tableAddress) + table.entries * 2,
            "the header rows follow their table");
    trackTotal += table.entries;
  }
  checkEq(trackTotal, 65, "the five segments cover FF3's 65 tracks");
  checkEq(kNesFf3TrackTables[2].bank, 0x36,
          "the $2B-$36 table is in bank $36, not the $39 Quantam's document prints");
}

void tableTests() {
  std::printf(" tables\n");
  // FF1: six tempo tables of sixteen frame counts, and the docs' first table verbatim.
  checkEq(ff1().lengthTables, 6, "FF1 has six length tables (docs/36 §3)");
  checkEq(ff1().lengthCodes, 16, "each has sixteen entries");
  const auto ff1Lengths = akseq::codec::nes::ff1TempoLengths();
  checkEq(static_cast<long long>(ff1Lengths.size()), 6 * 16, "the decoder carries all 96 frame counts");
  checkEq(ff1Lengths[0], 0xC0, "tempo $F9's first entry is $C0 (docs/36 §3)");
  checkEq(ff1Lengths[1], 0x60, "then $60");
  checkEq(ff1Lengths[5], 0x90, "and $90 at index 5, which is where the prose says it is");
  checkEq(ff1Lengths[8], 0xC0, "the first table repeats after eight entries");
  checkEq(ff1Lengths[15], 0x24, "and ends on $24");

  const auto speeds = akseq::codec::nes::ff1EnvSpeeds();
  checkEq(static_cast<long long>(speeds.size()), ff1().envelopeSpeedCount, "FF1's 16 envelope speeds");
  checkEq(speeds[0], 0x80, "the fastest envelope speed is $80 (16 steps per frame)");
  checkEq(speeds[15], 0x00, "and the slowest is $00");

  const auto patterns = akseq::codec::nes::ff1EnvPatterns();
  checkEq(static_cast<long long>(patterns.size()),
          static_cast<long long>(ff1().volumeEnvelopeCount) * ff1().volumeEnvelopeSize,
          "FF1's sixteen 32-entry patterns");
  checkEq(patterns[0], 0x0F, "pattern $E0 starts at full volume");

  const auto ff1Freqs = akseq::codec::nes::ff1NoteFreqs();
  checkEq(static_cast<long long>(ff1Freqs.size()), ff1().frequencyEntries, "FF1's 48-entry frequency table");
  checkEq(ff1Freqs[0], 0x0357, "octave 0 C is period $0357 (docs/36 §2.2)");

  // FF2: one duration table, and the same sixteen bytes FF3 uses.
  checkEq(ff2().lengthTables, 1, "FF2 has one duration table");
  checkEq(ff2().lengthTable, static_cast<long long>(akseq::codec::nes::kFf2TrackTableCpu) - 0x110,
          "FF2's duration table sits $110 below its track table (docs/37 §1.1/§2.2)");
  checkEq(ff2().trackTableAddress, akseq::codec::nes::kFf2TrackTableCpu, "FF2's track table address");
  checkEq(ff2().trackTableEntries, akseq::codec::nes::kFf2TrackCount, "FF2's 31 tracks");
  checkEq(ff2().trackTableStride, 2, "FF2's table is a word pointer per track");
  check(!ff2().inlineHeaders, "FF2's table holds pointers, not headers");
  const auto durations2 = akseq::codec::nes::ff2Durations();
  checkEq(static_cast<long long>(durations2.size()), 16, "FF2's sixteen durations");
  checkEq(durations2[0], 96, "a whole note is 96 ticks");
  checkEq(durations2[5], 24, "a quarter is 24");

  // FF3: the same durations, the 72-entry frequency and noise tables, and the indexed envelopes.
  const auto durations3 = akseq::codec::nes::ff3Durations();
  checkEq(static_cast<long long>(durations3.size()), 16, "FF3's sixteen durations");
  for (std::size_t i = 0; i < durations3.size(); ++i) {
    checkEq(durations3[i], durations2[i], "FF3's duration table is FF2's, byte for byte");
  }
  const auto ff3Freqs = akseq::codec::nes::ff3NoteFreqs();
  checkEq(static_cast<long long>(ff3Freqs.size()), ff3().frequencyEntries, "FF3's 72-entry frequency table");
  checkEq(ff3Freqs[0], 0x06AB, "octave 0 C is $06AB = C2 (docs/38 §2.2)");
  const auto noise = akseq::codec::nes::ff3NoiseKeys();
  checkEq(static_cast<long long>(noise.size()), ff3().noiseKeyEntries, "FF3's 72-entry noise table");
  checkEq(noise[48], 0x04, "octave 4 is the closed hi-hat row");
  checkEq(ff3().volumeEnvelopeCount, 41, "FF3 has 41 volume envelopes (docs/38 §4)");
  checkEq(ff3().pitchEnvelopeCount, 16, "and 16 pitch envelopes");
  checkEq(ff3().volumeEnvelopeSize, 6, "each volume envelope is three word pointers");
  checkEq(ff1().volumeEnvelopeTable, 0xB3C9, "FF1's envelope table is lut_EnvPatterns");
  checkEq(ff1().envelopeSpeedTable, 0xB3B9, "and its speed table is lut_EnvSpeeds");
}

void tickLawTests() {
  std::printf(" tick laws\n");
  check(ff1().tickLaw == NesTickLaw::FramePerTick, "FF1 ticks on the frame");
  checkEq(ff1().ticksPerSecond == kNesNtscFramesPerSecond, true, "at the NTSC frame rate");
  check(ff1().perChannelTempo, "FF1's tempo is per channel (docs/36 §3)");
  check(ff2().tickLaw == NesTickLaw::TempoBpm, "FF2's tempo byte is a real tempo");
  check(ff3().tickLaw == NesTickLaw::TempoBpm, "and so is FF3's");
  checkEq(ff2().ticksPerSecond == 0.0, true, "a tempo-driven tick has no fixed rate");
  checkEq(ff3().ticksPerSecond == 0.0, true, "and neither has FF3's");
  check(!ff2().perChannelTempo && !ff3().perChannelTempo, "neither has per-channel tempo");
  checkEq(ff3().defaultTempoBpm, 150, "FF3's default is 150 BPM (docs/38 §2.4)");
  checkEq(ff3().maxTempoBpm, 255, "its tempo byte is 1-255");
  checkEq(ff2().minTempoBpm, 2, "FF2's tempo range is 2-360 BPM (docs/37 §2.4)");
  checkEq(ff2().maxTempoBpm, 360, "up to 360");
  // The law behind FF2's numbers: BPM = 2 * operand, and the tick shrinks as the tempo rises.
  checkEq(static_cast<long long>(akseq::codec::nes::ff2TempoToBpm(75)), 150, "operand 75 is 150 BPM");
  check(akseq::codec::nes::ff2TickSeconds(150) < akseq::codec::nes::ff2TickSeconds(75),
        "a higher tempo means a shorter tick");
  check(akseq::codec::nes::ff2TickSeconds(75) > 0.0, "and a positive one");
}

}  // namespace

int main() {
  std::printf("nes_drivers: the FF1/FF2/FF3 ROM registry\n");
  lookupTests();
  voiceTests();
  addressTests();
  tableTests();
  tickLawTests();
  std::printf("nes_drivers: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
