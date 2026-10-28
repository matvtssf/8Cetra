// CHRONO TRIGGER's resident SFX samples, and the resident-SFX bank's LOOPS (docs/131).
//
// WHAT THIS PINS, and why each check would fail if the implementation were wrong:
//   * `ct_sfx_samples_generated.h` is the hardware truth for the nine boot-resident SFX samples: each
//     row's ROM address (a contiguous block at ROM 0x740B6), walked length, DIR loop offset, and the END
//     block's LOOP bit. The ROM bytes are re-walked HERE, so a table edited away from the cartridge fails;
//   * the same content is cross-checked against FF6's resident set for the five samples CT shares with it
//     (sha1 dca1f2f4 / b498c058 / a64e6372 / 598d6641 / a7f73a25), which two independent games agreeing on
//     is a much stronger content pin than either alone;
//   * THE LOOP DECISION IS THE HARDWARE'S. Every cartridge row in this bank has END=1 LOOP=1 in its BRR END
//     block; a row whose DIR loop equals its start is a WHOLE-SAMPLE LOOP, and the encoded PSX-ADPCM row
//     must carry a Loop-Start flag on block 0 and End|Repeat on its last block. The old
//     `loopOffset != 0` rule turned exactly those rows into one-shots, so this test FAILS on a build that
//     reinstates it (section D's falsifiability check makes that concrete instead of implied);
//   * the sample LIBRARIES' one-shot policies are NOT silently reverted: FF5's sfx1-3 and FF6's five tiny
//     resident rows are still `hasLoop = 0` in their generated libraries (the instrument-palette policy),
//     while the EFFECTS bank loops the same cartridge bytes. The two decisions are different on purpose and
//     each is pinned where it lives;
//   * the CT resident bank: base rows = 9 (one per DIR slot 0-8), `programMap[slot] = row`, the cartridge's
//     own loop points (offset 0 kept as 0), and the octave copies the pitch-range policy appends
//     (`octaveCopyOf`/`octaveShift`, and `programMap[slot + 6*octave]` pointing at them).
//
// Fixtures are the gitignored CTSNES/ FF4SNES/ FF5SNES/ FF6SNES/ directories; without them the check SKIPS
// (exit 3), per the repository's verification bar - a skip is not a pass.

#include "akseq/play/akao_bank.h"
#include "akseq/play/loop_alignment.h"
#include "akseq/play/player.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"

#include "akseq/chip/spu_rate.h"
#include "akseq/codec/snes/ct_sfx_samples_generated.h"
#include "akseq/codec/snes/ct_rom_slot_map_generated.h"
#include "akseq/codec/snes/ff5_sample_library_generated.h"
#include "akseq/codec/snes/ff6_sample_library_generated.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <vector>

#ifndef AKSEQ_CTSNES_DIR
#define AKSEQ_CTSNES_DIR "CTSNES"
#endif
#ifndef AKSEQ_FF4SNES_DIR
#define AKSEQ_FF4SNES_DIR "FF4SNES"
#endif
#ifndef AKSEQ_FF5SNES_DIR
#define AKSEQ_FF5SNES_DIR "FF5SNES"
#endif
#ifndef AKSEQ_FF6SNES_DIR
#define AKSEQ_FF6SNES_DIR "FF6SNES"
#endif

namespace {

using akseq::codec::snes::CtSfxSample;
using akseq::play::AkaoArticulation;
using akseq::play::AkaoBank;
using akseq::play::buildSnesResidentSfxBankForImport;
using akseq::play::buildSnesRomSlotBankForImport;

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

// The S-DSP pitch register a bank row would be played at for `key`: 4096 = the sample's own rate.
double pitchRegisterFor(int key, const AkaoArticulation& art) {
  return 4096.0 * std::pow(2.0, (static_cast<double>(key) - static_cast<double>(art.unityKey)) / 12.0) *
         std::pow(2.0, static_cast<double>(art.fineTuneCents) / 1200.0);
}

// THE AUDIBLE PITCH a bank row actually produces, in the same register units so it can be compared with the
// hardware traces directly. The chip consumes (pitch/4096)*44100 STORED frames a second; the transcoder may
// have stored the row at a different rate, so a row stored at R Hz comes out 44100/R times fast. A correct
// bank row therefore has to fold R into its unity key; this expression is what the user hears.
double audibleRegisterFor(int key, const AkaoArticulation& art) {
  if (art.storedRateHz == 0) return pitchRegisterFor(key, art);
  return pitchRegisterFor(key, art) * static_cast<double>(akseq::chip::spu::kSpuNativeRate) /
         static_cast<double>(art.storedRateHz);
}

// Cents from `measured` to `predicted` (positive = predicted is sharper).
double centsBetween(double predicted, double measured) {
  return 1200.0 * std::log2(predicted / measured);
}

std::vector<std::uint8_t> readFile(const std::string& path, bool& present) {
  std::ifstream file(path, std::ios::binary);
  present = static_cast<bool>(file);
  if (!present) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
}

// Walk whole 9-byte BRR blocks from `at` to the first END-flagged block. The same walk the generator and
// the bank builder do; returns 0 when no END block is inside `image`.
std::uint32_t walkBrrLength(std::span<const std::uint8_t> image, std::uint32_t at,
                            std::uint8_t* endHeader = nullptr) {
  for (std::uint32_t bytes = 9; at + bytes <= image.size(); bytes += 9) {
    const std::uint8_t header = image[at + bytes - 9u];
    if ((header & 1u) != 0u) {
      if (endHeader != nullptr) *endHeader = header;
      return bytes;
    }
  }
  return 0;
}

std::uint32_t readLe16(std::span<const std::uint8_t> image, std::size_t at) {
  return static_cast<std::uint32_t>(image[at] | (static_cast<std::uint32_t>(image[at + 1]) << 8));
}

// A cheap content fingerprint for the encoded rows: sha1 is not exposed by the core, and this is only a
// tamper/regression pin over bytes the project's own encoder produced (not a security property).
std::uint32_t fnv1a32(std::span<const std::uint8_t> bytes) {
  std::uint32_t hash = 2166136261u;
  for (const std::uint8_t byte : bytes) {
    hash ^= byte;
    hash *= 16777619u;
  }
  return hash;
}

// What the ENCODED PSX-ADPCM row says. `encodeSpuAdpcm` writes flags bit 0 = End, bit 1 = Repeat and
// bit 2 = Loop-Start (the block the repeat address latches), so this is the data the Player acts on.
struct EncodedLoop {
  bool ok = false;
  std::size_t blocks = 0;
  std::size_t loopStartBlocks = 0;
  std::size_t loopStartBlock = 0;
  std::uint8_t lastFlags = 0;
  std::size_t loopBlock = 0;
  bool looped() const { return (lastFlags & 0x02u) != 0u; }
};

EncodedLoop readEncodedLoop(const AkaoBank& bank, const AkaoArticulation& art) {
  EncodedLoop out;
  if (art.spuStart < bank.spuDest) return out;
  const std::size_t first = static_cast<std::size_t>(art.spuStart - bank.spuDest);
  if (first + 16 > bank.samples.size()) return out;
  for (std::size_t block = 0; block < 65536; ++block) {
    const std::size_t at = first + block * 16u;
    if (at + 16 > bank.samples.size()) return out;
    const std::uint8_t flags = bank.samples[at + 1u];
    if ((flags & 0x04u) != 0u) {
      ++out.loopStartBlocks;
      out.loopStartBlock = block;
    }
    ++out.blocks;
    if ((flags & 0x01u) != 0u) {
      out.lastFlags = flags;
      out.ok = true;
      break;
    }
  }
  out.loopBlock = art.spuLoop >= art.spuStart
                      ? static_cast<std::size_t>(art.spuLoop - art.spuStart) / 16u
                      : 0u;
  return out;
}

// The base rows of a resident-SFX bank: the builder appends the octave copies after each base row and
// marks them with `octaveCopyOf >= 0`, so the base rows are the ones that name a cartridge source. A CT bank
// also appends one PWM pulse row for DIR slot 16 (program 16); it is not a base row and is counted apart.
struct ResidentBankFacts {
  std::vector<const AkaoArticulation*> base;
  std::vector<const AkaoArticulation*> pwm;
  std::size_t copies = 0;
  std::size_t copyLinks = 0;      // copies whose octaveCopyOf names a base row
  std::size_t copiesOnGrid = 0;   // copies whose program-map entry names them
  std::size_t loopsFromCopies = 0;
};

ResidentBankFacts census(const AkaoBank& bank) {
  ResidentBankFacts facts;
  for (const AkaoArticulation& art : bank.articulations) {
    if (art.octaveCopyOf < 0) {
      if (art.sourceDirSlot == 16u) {
        facts.pwm.push_back(&art);
      } else {
        facts.base.push_back(&art);
      }
    } else {
      ++facts.copies;
      if (static_cast<std::size_t>(art.octaveCopyOf) < bank.articulations.size() &&
          bank.articulations[static_cast<std::size_t>(art.octaveCopyOf)].octaveCopyOf < 0) {
        ++facts.copyLinks;
      }
    }
  }
  return facts;
}

// ---- section A: the generated table against the CT cartridge -------------------------------------
// The nine rows as the oracle measured them: ROM address, walked length, DIR loop offset, END header.
struct PinnedCtRow {
  std::uint32_t romAddress;
  std::uint32_t lengthBytes;
  std::uint32_t loopOffsetBytes;
  std::uint8_t endHeader;
};
constexpr PinnedCtRow kPinnedCtRows[9] = {
    {0x0740B6u, 36u, 0u, 0x8B}, {0x0740DAu, 90u, 27u, 0x8B}, {0x074134u, 45u, 27u, 0x9B},
    {0x074161u, 63u, 27u, 0x7B}, {0x0741A0u, 45u, 27u, 0xBB}, {0x0741CDu, 18u, 0u, 0x97},
    {0x0741DFu, 45u, 27u, 0x9B}, {0x07420Cu, 90u, 27u, 0x7B}, {0x074266u, 81u, 27u, 0x8B},
};

// THE DRIVER'S PER-SLOT TUNING WORDS, measured at ARAM $1F00 in all 183 captures (little-endian), and the
// unity key / cents the format's law gives each. NOT unity 72: the Mesen cross-check below is why.
constexpr std::uint16_t kPinnedTuningWords[9] = {0x00E1, 0xC8C4, 0x00E1, 0x00E1, 0x0000,
                                                0x007A, 0x0019, 0x0000, 0x005A};
constexpr int kPinnedTuningUnity[9] = {71, 74, 71, 71, 69, 62, 67, 69, 64};
constexpr int kPinnedTuningCents[9] = {-23, 45, -23, -23, 0, -25, -39, 0, 22};

void checkGeneratedTable(std::span<const std::uint8_t> ctRom, std::span<const std::uint8_t> ff6Rom) {
  std::printf("\n[A] the generated CT resident-SFX table vs the cartridge\n");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxSampleCount), 9,
          "the generated table has the nine resident rows");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxDirPageAram), 0x1E00,
          "the DIR page is the $1E00 measured in every oracle capture");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxTuningTableAram), 0x1F00,
          "the tuning words live at the measured ARAM $1F00");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxResidentRomAddress), 0x0740B6,
          "the resident block starts at ROM 0x0740B6");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxResidentLengthBytes), 513,
          "the resident block spans 513 BRR bytes");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxOracleCaptureCount), 183,
          "the oracle census is 183 captures");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxEffectCount), 183,
          "the measured effect census is 183 listed effects");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxFirstWordEffectCount), 181,
          "181 listed effects have a first-word stream");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxSecondWordOnlyEffectCount), 2,
          "two listed effects (0x67, 0x80) have a second-word stream only");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxBothWordEffectCount), 170,
          "170 listed effects have two voices");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxSustainedEffectCount), 53,
          "the measured sustained-effect census is 53");

  std::uint32_t expectedAt = akseq::codec::snes::kCtSfxResidentRomAddress;
  std::uint32_t total = 0;
  std::size_t wholeSampleLoops = 0;
  for (std::size_t slot = 0; slot < akseq::codec::snes::kCtSfxSampleCount; ++slot) {
    const CtSfxSample& row = akseq::codec::snes::kCtSfxSamples[slot];
    const PinnedCtRow& pin = kPinnedCtRows[slot];
    const std::string label = "CT row " + std::to_string(slot);
    checkEq(row.dirSlot, static_cast<long long>(slot), label + ": dirSlot is the row index");
    checkEq(row.romAddress, static_cast<long long>(pin.romAddress),
            label + ": the ROM address is the pinned one");
    checkEq(row.romAddress, static_cast<long long>(expectedAt),
            label + ": the rows are the contiguous cartridge block");
    checkEq(row.lengthBytes, static_cast<long long>(pin.lengthBytes),
            label + ": the walked length is the pinned one");
    checkEq(row.loopOffsetBytes, static_cast<long long>(pin.loopOffsetBytes),
            label + ": the DIR loop offset is the pinned one");
    if (expectedAt > ctRom.size() || row.romAddress + row.lengthBytes > ctRom.size()) {
      check(false, label + ": ROM address is inside the cartridge");
      continue;
    }
    std::uint8_t endHeader = 0;
    const std::uint32_t walked = walkBrrLength(ctRom, row.romAddress, &endHeader);
    checkEq(walked, static_cast<long long>(row.lengthBytes),
            label + ": the cartridge walk gives the table's length");
    checkEq(static_cast<long long>(endHeader), static_cast<long long>(pin.endHeader),
            label + ": the END block header is the pinned one");
    checkEq(static_cast<long long>((endHeader >> 1) & 1u), 1,
            label + ": the cartridge END block says LOOP=1 (the hardware fact)");
    checkEq(static_cast<long long>(endHeader & 0x01u), 1,
            label + ": the cartridge END block says END=1");
    checkEq(static_cast<long long>(row.brrEndLoop), 1,
            label + ": the generated brrEndLoop is the END block's LOOP bit");
    checkEq(static_cast<long long>(row.hasLoop), 1,
            label + ": the decided hasLoop is that hardware bit (the effects bank loops it)");
    checkEq(static_cast<long long>(row.loopOffsetBytes % 9u), 0,
            label + ": the DIR loop offset is a whole BRR block");
    check(row.loopOffsetBytes < row.lengthBytes,
          label + ": the DIR loop offset is inside the stream");
    // The DIR loop word is the cartridge's own: it is the generator's aramLoop - aramStart.
    checkEq(static_cast<long long>(row.aramLoop - row.aramStart),
            static_cast<long long>(row.loopOffsetBytes),
            label + ": the ARAM loop word and the loop offset are the same fact");
    // The content hash is the sha1 prefix of the payload the cartridge holds at that address.
    check(row.contentHash != 0, label + ": the row carries a content hash");
    // THE TUNING WORD AND THE LAW'S RESOLVED VALUES (ARAM $1F00 -> unity key/cents). The bank's pitch is
    // these facts; a header edited away from them is the defect the Mesen cross-check found.
    checkEq(static_cast<long long>(row.tuningWord), static_cast<long long>(kPinnedTuningWords[slot]),
            label + ": the ARAM $1F00 tuning word is the pinned one");
    checkEq(static_cast<long long>(row.unityKey), static_cast<long long>(kPinnedTuningUnity[slot]),
            label + ": the word's unity key is the pinned one");
    checkEq(static_cast<long long>(row.fineTuneCents),
            static_cast<long long>(kPinnedTuningCents[slot]),
            label + ": the word's residual cents are the pinned ones");
    int lawUnity = 0;
    int lawCents = 0;
    akseq::play::snesTuningKeyForWord(row.tuningWord, lawUnity, lawCents);
    checkEq(static_cast<long long>(lawUnity), static_cast<long long>(row.unityKey),
            label + ": the format's tuning law resolves the header's unity key");
    checkEq(static_cast<long long>(lawCents), static_cast<long long>(row.fineTuneCents),
            label + ": the format's tuning law resolves the header's cents");
    if (row.loopOffsetBytes == 0) ++wholeSampleLoops;
    total += row.lengthBytes;
    expectedAt += row.lengthBytes;
  }
  checkEq(static_cast<long long>(total), 513, "the nine rows span the whole resident block");
  checkEq(static_cast<long long>(expectedAt),
          static_cast<long long>(akseq::codec::snes::kCtSfxResidentRomAddress) + 513,
          "the block ends where the table says");
  checkEq(static_cast<long long>(wholeSampleLoops), 2,
          "exactly two rows are whole-sample loops (DIR slots 0 and 5)");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxWholeSampleLoopRows), 2,
          "the header names the two whole-sample-loop rows");
  check(kPinnedTuningUnity[5] != 72 && kPinnedTuningUnity[0] != 72 && kPinnedTuningUnity[1] != 72,
        "the measured resident tuning is NOT unity 72 (slot 5 is unity 62 and slot 1 is unity 74)");

  // THE CROSS-GAME CONTENT PIN: five CT rows are byte-identical to FF6 resident library rows.
  struct SharedRow { std::size_t ctSlot; std::size_t ff6Row; };
  static constexpr SharedRow kShared[] = {{0, 0}, {3, 3}, {4, 4}, {5, 5}, {8, 7}};
  for (const SharedRow& shared : kShared) {
    const CtSfxSample& ct = akseq::codec::snes::kCtSfxSamples[shared.ctSlot];
    const akseq::codec::snes::Ff6LibrarySample& ff6 =
        akseq::codec::snes::kFf6LibrarySamples[shared.ff6Row];
    const std::string label = "CT slot " + std::to_string(shared.ctSlot) +
                              " is FF6 resident row " + std::to_string(shared.ff6Row);
    checkEq(ff6.lengthBytes, static_cast<long long>(ct.lengthBytes),
            label + ": the two games' rows have the same length");
    checkEq(ff6.loopOffset, static_cast<long long>(ct.loopOffsetBytes),
            label + ": the two games' rows have the same loop offset");
    check(ff6.romAddress + ff6.lengthBytes <= ff6Rom.size(), label + ": the FF6 row is inside its ROM");
    if (ff6.romAddress + ff6.lengthBytes <= ff6Rom.size()) {
      const bool same = std::equal(ctRom.begin() + ct.romAddress,
                                   ctRom.begin() + ct.romAddress + ct.lengthBytes,
                                   ff6Rom.begin() + ff6.romAddress);
      check(same, label + ": the two games hold the same bytes (the content hash agrees)");
    }
  }
}

// ---- section B: the instrument libraries' one-shot policies are NOT reverted ---------------------
void checkLibraryPolicyRetained() {
  std::printf("\n[B] the sample libraries keep their one-shot policies (not silently reverted)\n");
  // FF5 sfx1/sfx2/sfx3 are the documented pulse-train one-shots of the INSTRUMENT library.
  for (std::size_t row = 0; row < 3; ++row) {
    checkEq(akseq::codec::snes::kFf5LibrarySamples[row].hasLoop, 0,
            "FF5 library row " + std::to_string(row) +
                " keeps hasLoop=0 (the pulse-train one-shot policy)");
  }
  checkEq(akseq::codec::snes::kFf5LibrarySamples[3].hasLoop, 1,
          "FF5 library row 3 (sfx4) keeps its loop");
  checkEq(akseq::codec::snes::kFf5LibrarySamples[4].hasLoop, 1,
          "FF5 library row 4 (sfx5) keeps its loop");
  // FF6's five tiny resident rows are one-shot in that library (same content as FF5's/CT's tiny rows).
  for (const std::size_t row : {0u, 1u, 2u, 5u, 6u}) {
    checkEq(akseq::codec::snes::kFf6LibrarySamples[row].hasLoop, 0,
            "FF6 library row " + std::to_string(row) +
                " keeps hasLoop=0 (the five tiny resident SFX policy)");
  }
  for (const std::size_t row : {3u, 4u, 7u}) {
    checkEq(akseq::codec::snes::kFf6LibrarySamples[row].hasLoop, 1,
            "FF6 library row " + std::to_string(row) + " keeps its loop");
  }
  // AND THE DIFFERENCE IS THE POINT: the cartridge data for the same bytes says LOOP. The resident-SFX
  // bank follows the cartridge (it reproduces effects); the library keeps the instrument decision.
  checkEq(static_cast<long long>(akseq::codec::snes::kFf6LibrarySamples[0].lengthBytes), 36,
          "FF6 row 0 is the 36-byte tiny sample whose END block the bank loops");
}

// ---- section C: the banks' loop decision, measured on the encoded data ---------------------------
struct ExpectedRow {
  std::uint32_t romOffset;
  std::uint32_t lengthBytes;
  std::uint32_t loopOffset;
  bool looped;
};

// Check every base row of a resident bank against the cartridge facts and the encoded loop flags.
std::size_t checkResidentBank(const AkaoBank& bank, const std::vector<ExpectedRow>& expected,
                              const std::string& game, std::size_t* loopedRows,
                              std::size_t* oneShotRows) {
  const ResidentBankFacts facts = census(bank);
  checkEq(static_cast<long long>(facts.base.size()),
          static_cast<long long>(expected.size()), game + ": base resident rows");
  *loopedRows = 0;
  *oneShotRows = 0;
  for (std::size_t i = 0; i < facts.base.size() && i < expected.size(); ++i) {
    const AkaoArticulation& art = *facts.base[i];
    const ExpectedRow& want = expected[i];
    const std::string label = game + " row " + std::to_string(i);
    const EncodedLoop loop = readEncodedLoop(bank, art);
    check(loop.ok, label + ": the encoded row has an End-flagged block");
    if (!loop.ok) continue;
    check(art.spuStart >= bank.spuDest &&
              art.spuStart + 16 <= bank.spuDest + static_cast<std::uint32_t>(bank.samples.size()),
          label + ": the row's samples are inside the bank's section");
    checkEq(static_cast<long long>(art.sourceBrrOffset),
            static_cast<long long>(want.romOffset), label + ": the row's cartridge BRR address");
    checkEq(static_cast<long long>(art.sourceBrrBytes),
            static_cast<long long>(want.lengthBytes), label + ": the row's walked BRR length");
    checkEq(static_cast<long long>(art.sourceBrrLoop),
            static_cast<long long>(want.loopOffset),
            label + ": the row keeps the DIR loop offset (0 included)");
    checkEq(static_cast<long long>(art.sourceDirSlot), static_cast<long long>(i),
            label + ": the row carries its DIR slot");
    // THE BASE ROW IS WHERE THE PROGRAM MAP SAYS: the builder appends each row's octave copies directly
    // after it, so the base rows are NOT a contiguous prefix -- the map, not the array position, is the
    // contract the Player reads.
    check(static_cast<std::size_t>(bank.programMap[i]) < bank.articulations.size(),
          label + ": program " + std::to_string(i) + " maps into the bank");
    if (static_cast<std::size_t>(bank.programMap[i]) < bank.articulations.size()) {
      check(&bank.articulations[static_cast<std::size_t>(bank.programMap[i])] == &art,
            label + ": program " + std::to_string(i) + " maps to its own base row");
    } else {
      check(false, label + ": program " + std::to_string(i) + " maps to its own base row");
    }
    if (want.looped) {
      ++*loopedRows;
      check(loop.looped(), label + ": the encoded data carries End|Repeat (it is a loop)");
      checkEq(static_cast<long long>(loop.loopStartBlocks), 1,
              label + ": exactly one Loop-Start block latches the repeat address");
      checkEq(static_cast<long long>(loop.loopStartBlock),
              static_cast<long long>(loop.loopBlock),
              label + ": the Loop-Start block IS the loop point (offset 0 for a whole-sample loop)");
      if (want.loopOffset == 0) {
        // A WHOLE-SAMPLE LOOP: the encoded loop point must still be the row's first block. This is the
        // exact case the old `loopOffset != 0` rule destroyed; a build that reintroduces it fails here.
        checkEq(static_cast<long long>(loop.loopBlock), 0,
                label + ": a DIR loop-at-start row loops from its first encoded block");
      } else {
        check(loop.loopBlock > 0, label + ": an interior loop does not loop from block 0");
      }
    } else {
      ++*oneShotRows;
      check(!loop.looped(), label + ": a one-shot does not carry End|Repeat");
      checkEq(static_cast<long long>(loop.loopStartBlocks), 0,
              label + ": a one-shot has no Loop-Start block");
    }
    std::printf("  %-14s row %zu: BRR 0x%06X len %3u loop off %2u -> encoded %zu block(s), loop block "
                "%zu, last flags 0x%02X => %s\n",
                game.c_str(), i, art.sourceBrrOffset, art.sourceBrrBytes, art.sourceBrrLoop,
                loop.blocks, loop.loopBlock, loop.lastFlags, want.looped ? "LOOPED" : "ONE-SHOT");
  }
  // THE OCTAVE COPIES: they are not source rows, they link back to a base ARTICULATION index in
  // `octaveCopyOf`, and a copy of a looped base row loops too. Their program-map entries can be SHADOWED by
  // a later base row or a later copy (the program space is slot + 6*octave, which collides once there are
  // more than six base slots); the Player reaches a copy by `octaveCopyOf`, so a shadowed entry is not a
  // defect and both are counted.
  std::size_t copiesLoop = 0;
  std::size_t copiesReachable = 0;
  std::size_t copiesShadowed = 0;
  std::size_t copiesOfLoopedBase = 0;
  for (std::size_t artIndex = 0; artIndex < bank.articulations.size(); ++artIndex) {
    const AkaoArticulation& art = bank.articulations[artIndex];
    if (art.octaveCopyOf < 0) continue;
    const bool linksToBase =
        static_cast<std::size_t>(art.octaveCopyOf) < bank.articulations.size() &&
        bank.articulations[static_cast<std::size_t>(art.octaveCopyOf)].octaveCopyOf < 0;
    check(linksToBase, game + ": every octave copy's octaveCopyOf names a base articulation");
    if (linksToBase) {
      const std::size_t baseArt = static_cast<std::size_t>(art.octaveCopyOf);
      // Is that base row a looped one? Re-derive its encoded state.
      const EncodedLoop baseLoop = readEncodedLoop(bank, bank.articulations[baseArt]);
      if (baseLoop.ok && baseLoop.looped()) ++copiesOfLoopedBase;
    }
    check(art.octaveShift == 1 || art.octaveShift == 2,
          game + ": every octave copy says which octave it is");
    check(art.sourceBrrOffset == 0, game + ": an octave copy has no cartridge source of its own");
    const EncodedLoop copyLoop = readEncodedLoop(bank, art);
    if (copyLoop.ok && copyLoop.looped()) ++copiesLoop;
    // THE COPY'S PROGRAM IS ITS BASE ROW'S DIR SLOT + 6*octave, which is how the builder writes it; the
    // octaveCopyOf field is an ARTICULATION index, not a slot. A later base row or copy can overwrite the
    // same program (they collide once there are more than six base slots), so reachable and shadowed are
    // both measured.
    std::size_t baseSlot = facts.base.size();
    if (linksToBase) {
      for (std::size_t b = 0; b < facts.base.size(); ++b) {
        if (facts.base[b] == &bank.articulations[static_cast<std::size_t>(art.octaveCopyOf)]) {
          baseSlot = b;
          break;
        }
      }
    }
    const int program = static_cast<int>(baseSlot) + 6 * static_cast<int>(art.octaveShift);
    if (baseSlot < facts.base.size() && program >= 0 &&
        static_cast<std::size_t>(program) < bank.programMap.size() &&
        bank.programMap[static_cast<std::size_t>(program)] == static_cast<std::int32_t>(artIndex)) {
      ++copiesReachable;
    } else {
      ++copiesShadowed;
    }
  }
  checkEq(static_cast<long long>(copiesReachable + copiesShadowed),
          static_cast<long long>(facts.copies), game + ": every octave copy is classified");
  checkEq(static_cast<long long>(copiesLoop), static_cast<long long>(copiesOfLoopedBase),
          game + ": every octave copy of a looped base row loops too");
  // THE PWM PULSE ROW (CT only): DIR slot 16, reached by program 16, five encoded PSX blocks with the loop
  // at block 1 (one silent attack block, then the four-block loop the driver's pulse has), and no octave
  // copies of its own.
  for (const AkaoArticulation* art : facts.pwm) {
    const std::string label = game + " PWM row";
    checkEq(static_cast<long long>(art->sourceDirSlot), 16, label + ": sourceDirSlot is DIR slot 16");
    checkEq(static_cast<long long>(art->sourceBrrBytes), 45,
            label + ": sourceBrrBytes is the measured 45-byte pulse");
    checkEq(static_cast<long long>(art->sourceBrrOffset), 0x74087,
            label + ": the cartridge pulse template is ROM 0x074087");
    checkEq(static_cast<long long>(art->sourceBrrLoop), 9,
            label + ": the template's loop is 9 bytes in (block 1)");
    checkEq(static_cast<long long>(art->spuLoop - art->spuStart), 16,
            label + ": the loop is block 1, after the silent attack block");
    checkEq(static_cast<long long>(art->storedRateHz), 56000,
            label + ": the row is stored at the measured 56 kHz pulse rate");
    check(bank.programMap.size() > 16u && bank.programMap[16] >= 0 &&
              static_cast<std::size_t>(bank.programMap[16]) < bank.articulations.size() &&
              &bank.articulations[static_cast<std::size_t>(bank.programMap[16])] == art,
          label + ": program 16 maps to the PWM row");
    const EncodedLoop loop = readEncodedLoop(bank, *art);
    check(loop.ok, label + ": the encoded row has an End-flagged block");
    checkEq(static_cast<long long>(loop.blocks), 5, label + ": five PSX blocks (attack + 4-block loop)");
    checkEq(static_cast<long long>(loop.loopStartBlocks), 1, label + ": exactly one Loop-Start block");
    checkEq(static_cast<long long>(loop.loopStartBlock), 1, label + ": the Loop-Start is block 1");
    checkEq(static_cast<long long>(loop.lastFlags), 3, label + ": the last block is End|Repeat");
    const std::size_t pwmIndex = static_cast<std::size_t>(art - bank.articulations.data());
    if (pwmIndex < bank.articulationNames.size()) {
      check(bank.articulationNames[pwmIndex] == "PWM pulse (instrument 16)",
            label + ": the row has the music bank's PWM name");
    }
    check(bank.pwmPulse.has_value(), label + ": the bank carries the PwmPulse animation law");
    if (bank.pwmPulse.has_value()) {
      const AkaoBank::PwmPulse& pulse = *bank.pwmPulse;
      checkEq(static_cast<long long>(pulse.startAddress), static_cast<long long>(art->spuStart),
              label + ": the animation starts at the row");
      checkEq(static_cast<long long>(pulse.loopAddress), static_cast<long long>(art->spuLoop),
              label + ": the animation writes at the row's loop");
      checkEq(static_cast<long long>(pulse.attackBytes), 16, label + ": one silent attack block");
      checkEq(static_cast<long long>(pulse.frames.size()), 31,
              label + ": the measured 31-frame duty set");
    }
  }
  std::printf("  %s: %zu base row(s), %zu octave copy(ies) (%zu reachable by program, %zu shadowed by a "
              "later base row/copy), %zu PWM row(s)\n",
              game.c_str(), facts.base.size(), facts.copies, copiesReachable, copiesShadowed,
              facts.pwm.size());
  return facts.copies;
}

// The SHELL reaches this builder with the V4-CT provenance id ("ct") while the import registry uses "ff6";
// both ids must build the SAME Chrono Trigger bank, because the IMAGE carries the variant. This is the
// shipped call: ui/shell.cpp stamps driverId_ = "ct" for a V4-CT image, so a builder that only knows "ff6"
// returns null and the shell silently falls back to the CT MUSIC slot bank for an effect.
void checkCtIdAlias(std::span<const std::uint8_t> ctRom) {
  std::printf("\n[G] the shell's V4-CT id \"ct\" selects the same resident bank as the registry id \"ff6\"\n");
  std::string detailCt;
  std::string detailFf6;
  const std::shared_ptr<const AkaoBank> byCt =
      buildSnesResidentSfxBankForImport("ct", ctRom, &detailCt);
  const std::shared_ptr<const AkaoBank> byFf6 =
      buildSnesResidentSfxBankForImport("ff6", ctRom, &detailFf6);
  check(byCt != nullptr, "the resident SFX bank is built for the shell's \"ct\" id");
  check(byFf6 != nullptr, "the resident SFX bank is built for the registry's \"ff6\" id");
  if (byCt == nullptr || byFf6 == nullptr) {
    std::printf("  ct detail: %s\n  ff6 detail: %s\n", detailCt.c_str(), detailFf6.c_str());
    return;
  }
  std::printf("  (ct) detail: %s\n", detailCt.c_str());
  check(detailCt.find("Chrono Trigger resident SFX bank") != std::string::npos,
        "the \"ct\" id selects the CT resident row set, not FF6's rows");
  check(detailCt == detailFf6, "the two ids report the same bank detail line");
  const ResidentBankFacts ctFacts = census(*byCt);
  const ResidentBankFacts ff6Facts = census(*byFf6);
  checkEq(static_cast<long long>(ctFacts.base.size()), 9,
          "the \"ct\" id builds the nine base rows");
  checkEq(static_cast<long long>(ctFacts.base.size()),
          static_cast<long long>(ff6Facts.base.size()), "both ids build the same base row count");
  checkEq(static_cast<long long>(byCt->articulations.size()),
          static_cast<long long>(byFf6->articulations.size()), "both ids build the same row count");
  check(byCt->programMap == byFf6->programMap, "both ids build the same program map");
  check(byCt->samples == byFf6->samples, "both ids build the same encoded sample bytes");
  std::size_t looped = 0;
  for (const AkaoArticulation* art : ctFacts.base) {
    const EncodedLoop loop = readEncodedLoop(*byCt, *art);
    if (loop.ok && loop.looped()) ++looped;
  }
  checkEq(static_cast<long long>(looped), 9, "the \"ct\" id's nine base rows all loop");
}

// The CT branch is integrity-gated on the generated table, and a gate that cannot fail proves nothing. These
// are the two ways an image could stop being the one the table describes, each checked to REFUSE the bank:
// an END block that no longer says LOOP, and a resident block whose walked length moved.
void checkCtTamperRefusal(std::span<const std::uint8_t> ctRom) {
  std::printf("\n[H] a tampered CT resident block is refused, not played\n");
  {
    std::vector<std::uint8_t> tampered(ctRom.begin(), ctRom.end());
    const CtSfxSample& row = akseq::codec::snes::kCtSfxSamples[3];
    const std::size_t endHeaderAt =
        static_cast<std::size_t>(row.romAddress + row.lengthBytes) - 9u;
    tampered[endHeaderAt] = static_cast<std::uint8_t>(tampered[endHeaderAt] & ~0x02u);
    std::string detail;
    const std::shared_ptr<const AkaoBank> bank =
        buildSnesResidentSfxBankForImport("ct", tampered, &detail);
    check(bank == nullptr, "a CT image whose row 3 END block lost its LOOP bit is refused");
    check(detail.find("LOOP bit") != std::string::npos || detail.find("loop") != std::string::npos,
          "the refusal names the END-block LOOP-bit disagreement");
    std::printf("  tampered LOOP bit detail: %s\n", detail.c_str());
  }
  {
    std::vector<std::uint8_t> tampered(ctRom.begin(), ctRom.end());
    const CtSfxSample& row = akseq::codec::snes::kCtSfxSamples[1];
    // Turn row 1's first block into an END block: its walked length collapses to 9 bytes.
    tampered[row.romAddress] = static_cast<std::uint8_t>(tampered[row.romAddress] | 0x01u);
    std::string detail;
    const std::shared_ptr<const AkaoBank> bank =
        buildSnesResidentSfxBankForImport("ct", tampered, &detail);
    check(bank == nullptr, "a CT image whose row 1 length no longer matches the table is refused");
    check(detail.find("generated table") != std::string::npos,
          "the refusal names the generated table's length");
    std::printf("  tampered length detail: %s\n", detail.c_str());
  }
}

// THE PWM ROW IS THE SAME ROW THE CT MUSIC SLOT BANKS APPEND. The resident bank calls the same
// `appendCtPwmPulseRow` the cartridge music route calls, and this is the cross-route pin: for a CT ROM song
// whose generated plan says the slot-16 pulse applies, the two banks' PWM rows must be identical — encoded
// sample bytes (5 PSX blocks), animation law (31 frames, 3.048 Hz triangle, 33/64..63/64 duty, one attack
// block), tuning, rate and name.
void checkCtPwmMatchesMusicBank(std::span<const std::uint8_t> ctRom) {
  std::printf("\n[I] the CT resident bank's PWM row vs the music slot bank's\n");
  std::string residentDetail;
  const std::shared_ptr<const AkaoBank> resident =
      buildSnesResidentSfxBankForImport("ct", ctRom, &residentDetail);
  check(resident != nullptr, "the CT resident SFX bank is built");
  if (resident == nullptr) return;
  const ResidentBankFacts residentFacts = census(*resident);
  checkEq(static_cast<long long>(residentFacts.pwm.size()), 1,
          "the resident CT bank has exactly one PWM row (DIR slot 16)");
  if (residentFacts.pwm.empty()) return;
  const AkaoArticulation& pwmArt = *residentFacts.pwm.front();
  int songIndex = -1;
  for (int i = 0; i < static_cast<int>(akseq::codec::snes::kCtRomSongCount); ++i) {
    const akseq::codec::snes::CtRomSongPlan& plan = akseq::codec::snes::kCtRomSongPlans[i];
    if (plan.pwm != 0 && plan.matched != 0) {
      songIndex = i;
      break;
    }
  }
  check(songIndex >= 0, "a CT ROM song plan carries the slot-16 PWM row");
  if (songIndex < 0) return;
  std::string musicDetail;
  const std::shared_ptr<const AkaoBank> music =
      buildSnesRomSlotBankForImport(ctRom, songIndex, &musicDetail);
  check(music != nullptr, "the CT music slot bank builds for song " + std::to_string(songIndex));
  if (music == nullptr) return;
  const AkaoArticulation* musicPwm = nullptr;
  for (const AkaoArticulation& art : music->articulations) {
    if (art.octaveCopyOf < 0 && art.sourceDirSlot == 16u) {
      musicPwm = &art;
      break;
    }
  }
  check(musicPwm != nullptr, "the music slot bank carries the PWM row");
  if (musicPwm == nullptr) return;

  // THE ENCODED SAMPLE BYTES: five 16-byte PSX blocks per row, byte-identical across the two routes.
  constexpr std::size_t kPwmSampleBytes = 5u * 16u;
  const std::size_t residentAt = static_cast<std::size_t>(pwmArt.spuStart - resident->spuDest);
  const std::size_t musicAt = static_cast<std::size_t>(musicPwm->spuStart - music->spuDest);
  const bool inRange = residentAt + kPwmSampleBytes <= resident->samples.size() &&
                       musicAt + kPwmSampleBytes <= music->samples.size();
  check(inRange, "both PWM rows' sample bytes are inside their banks");
  if (inRange) {
    const std::span<const std::uint8_t> residentBytes(resident->samples.data() + residentAt,
                                                      kPwmSampleBytes);
    const std::span<const std::uint8_t> musicBytes(music->samples.data() + musicAt, kPwmSampleBytes);
    check(std::equal(residentBytes.begin(), residentBytes.end(), musicBytes.begin()),
          "the two routes' PWM sample bytes are identical");
    // THE PINNED FINGERPRINT of those 80 bytes (the helper's output cannot drift unnoticed).
    const std::uint32_t hash = fnv1a32(residentBytes);
    std::printf("  PWM encoded sample: %zu bytes, fnv1a32 = 0x%08X\n", kPwmSampleBytes,
                static_cast<unsigned>(hash));
    checkEq(static_cast<long long>(hash), 0xCF0EE98Dll,
            "the PWM row's 80 encoded bytes are the pinned output (fnv1a32 0xCF0EE98D)");
  }
  checkEq(static_cast<long long>(pwmArt.spuLoop - pwmArt.spuStart),
          static_cast<long long>(musicPwm->spuLoop - musicPwm->spuStart),
          "the two routes' PWM loop blocks agree");
  checkEq(pwmArt.storedRateHz, musicPwm->storedRateHz, "the two routes' PWM stored rate agree");
  checkEq(pwmArt.unityKey, musicPwm->unityKey, "the two routes' PWM unity key agree");
  checkEq(pwmArt.fineTuneCents, musicPwm->fineTuneCents, "the two routes' PWM fine tuning agree");
  checkEq(pwmArt.sourceBrrBytes, musicPwm->sourceBrrBytes,
          "the two routes' PWM source byte count agree (45)");
  check(resident->pwmPulse.has_value() && music->pwmPulse.has_value(),
        "both banks carry the PwmPulse animation law");
  if (resident->pwmPulse.has_value() && music->pwmPulse.has_value()) {
    const AkaoBank::PwmPulse& a = *resident->pwmPulse;
    const AkaoBank::PwmPulse& b = *music->pwmPulse;
    checkEq(static_cast<long long>(a.frames.size()), static_cast<long long>(b.frames.size()),
            "the two routes' PWM frame counts agree");
    checkEq(static_cast<long long>(a.frames.size()), 31, "the measured PWM frame set is 31 frames");
    check(a.lfoHz == b.lfoHz && a.updateHz == b.updateHz, "the two routes' PWM rates agree");
    check(a.dutyMin == b.dutyMin && a.dutyMax == b.dutyMax, "the two routes' PWM duty range agrees");
    checkEq(static_cast<long long>(a.attackBytes), 16, "the PWM attack block is one PSX block");
  }
  // NAME: the helper names both rows "PWM pulse (instrument 16)".
  const std::size_t residentPwmIndex =
      static_cast<std::size_t>(&pwmArt - resident->articulations.data());
  const std::size_t musicPwmIndex = static_cast<std::size_t>(musicPwm - music->articulations.data());
  check(residentPwmIndex < resident->articulationNames.size() &&
            resident->articulationNames[residentPwmIndex] == "PWM pulse (instrument 16)",
        "the resident bank names the row like the music bank does");
  check(musicPwmIndex < music->articulationNames.size() &&
            music->articulationNames[musicPwmIndex] == "PWM pulse (instrument 16)",
        "the music bank names its PWM row the same way");
}

// THE TUNING WORDS, THE STORED-RATE FOLD, AND THE DEFAULT PROGRAM: the three pitch facts the CT resident
// bank has to get right. The user's report this section answers: "the sound effect 'Cursor' sounds like
// it's the right sample but the note sounds off tune."
//
// THE LAW, and why the fold is not optional. The hardware plays a note at
//     p_hw = 4096 * 2^((key - wordUnity)/12 + wordCents/1200)
// (Mesen register traces: effect 0x88 slot 5 key 79 -> 10832; 0x4B slot 2 key 72 -> 4280 and slot 6 key 83
// -> 10088). Our chip consumes (pitch/4096)*44100 STORED frames a second, while the transcoder may store a
// row at a rate other than the chip's own 44100 clock, so the same register plays the row faster/slower:
//     audible pitch = 4096 * 2^((key-unity)/12 + cents/1200) * 44100/storedRate
// The bank row therefore needs the SAME `- rateTuningShift(storedRate)` fold every other SNES bank applies
// (FF4/FF5/FF6 and the CT music slot bank). MEASURED row rates: seven of the nine CT rows are stored at
// 56000 Hz (fold +4 semitones +14 cents) and two (slots 0 and 5) at 28000 Hz (fold -8 +14). With the word
// applied but NOT folded, every non-44100 row plays 12*log2(44100/storedRate) cents wrong: -413.6 for the
// seven 56000 rows (effect 0x00 Cursor, whose slot-2 note is key 77) and +786 for slots 0/5; the CT music
// slot bank and the three other games' resident banks fold. THE NO-FOLD CHECK BELOW FAILS ON THAT BANK.
//
// The transcode's loop-length correction is measured ZERO on every base row (whole-block loops, exact plans),
// so a base row's cents are the word's cents plus the fold's residual cents. The octave copies are stored at
// 44100 (the small decimated bodies cannot solve on the 28-sample grid) except slot 0's +1 copy at 28000, so
// each copy must fold by ITS OWN stored rate -- inheriting the base row's folded unity without the copy's
// rate is wrong for exactly the copies whose rates differ.
void checkCtTuningAndDefault(std::span<const std::uint8_t> ctRom) {
  std::printf("\n[J] the CT resident bank's tuning words, stored-rate fold and default program\n");
  std::string detail;
  const std::shared_ptr<const AkaoBank> bank =
      buildSnesResidentSfxBankForImport("ct", ctRom, &detail);
  check(bank != nullptr, "the CT resident SFX bank is built for the tuning checks");
  if (bank == nullptr) return;
  const ResidentBankFacts facts = census(*bank);
  checkEq(static_cast<long long>(facts.base.size()), 9, "nine base rows carry the tuning words");
  if (facts.base.size() < 9) return;

  // THE MEASURED TRANSCODE RATE of every base row. These are not cartridge facts: they are what
  // `planExactLoop` chooses for each row's loop body, and they are what makes the fold necessary. A change
  // in the loop solver that moves one of these is a pitch change and must be re-measured, not absorbed.
  // (2026-10-27: the looped END block's dropped final sample -- docs/135 -- changed each row's loop period,
  // so the solver picked new rates; the fold cancels them, and the audible-register checks below still pass.)
  constexpr std::uint32_t kPinnedStoredRate[9] = {32000, 56000, 56000, 56000, 56000,
                                                  56000, 56000, 56000, 56000};
  const auto shiftOf = [](std::uint32_t rateHz) {
    return akseq::play::rateTuningShift(static_cast<double>(rateHz));
  };
  for (std::size_t slot = 0; slot < 9; ++slot) {
    const AkaoArticulation& art = *facts.base[slot];
    const std::string label = "CT slot " + std::to_string(slot);
    const akseq::play::RateTuningShift shift = shiftOf(art.storedRateHz);
    checkEq(static_cast<long long>(art.storedRateHz),
            static_cast<long long>(kPinnedStoredRate[slot]),
            label + ": the transcode stored rate the fold is computed from");
    checkEq(static_cast<long long>(art.unityKey),
            static_cast<long long>(kPinnedTuningUnity[slot] - shift.semitones),
            label + ": unity key = the driver's word law MINUS the stored-rate fold");
    checkEq(static_cast<long long>(art.fineTuneCents),
            static_cast<long long>(kPinnedTuningCents[slot] + shift.cents),
            label + ": cents = the word's residual + the fold's residual (base loop correction measured 0)");
    std::printf("  %s: word 0x%04X -> unity %d, cents %d; stored %u Hz (fold %+d semis %+d cents)\n",
                label.c_str(), static_cast<unsigned>(kPinnedTuningWords[slot]), art.unityKey,
                art.fineTuneCents, static_cast<unsigned>(art.storedRateHz), shift.semitones, shift.cents);
  }
  // THE OCTAVE COPIES FOLD BY THEIR OWN RATE. `kPinnedCopyLoopCents` is the transcode's loop-snap
  // correction MEASURED per copy (not derived here): the decimated bodies mostly fall back to 44100 and the
  // snap can be large, so it is pinned as the encoder's output, exactly like the PWM row's byte pin. The
  // check that matters for this defect is the unity/cents arithmetic: word law + the COPY's rate fold.
  constexpr int kPinnedCopyLoopCents[15] = {0, 418, 151, -574, 418, 1618, 418, 418,
                                            418, 1618, 418, 1618, 418, 151, 418};
  {
    std::size_t copy = 0;
    for (const AkaoArticulation& art : bank->articulations) {
      if (art.octaveCopyOf < 0) continue;
      if (copy >= 15) break;
      const AkaoArticulation& base = bank->articulations[static_cast<std::size_t>(art.octaveCopyOf)];
      const std::size_t baseSlot = static_cast<std::size_t>(base.sourceDirSlot);
      const akseq::play::RateTuningShift shift = shiftOf(art.storedRateHz);
      checkEq(static_cast<long long>(art.unityKey),
              static_cast<long long>(kPinnedTuningUnity[baseSlot] - shift.semitones +
                                     12 * static_cast<int>(art.octaveShift)),
              "octave copy " + std::to_string(copy) +
                  ": unity = word law - the COPY's rate fold + 12*octave");
      checkEq(static_cast<long long>(art.fineTuneCents),
              static_cast<long long>(kPinnedTuningCents[baseSlot] + shift.cents +
                                     kPinnedCopyLoopCents[copy]),
              "octave copy " + std::to_string(copy) +
                  ": cents = word residual + the COPY's fold residual + its measured loop correction");
      ++copy;
    }
    checkEq(static_cast<long long>(copy), 15, "all fifteen octave copies were checked");
  }
  // THE COPY RATES ARE NOT THE BASE ROWS' RATES. Printed because a copy arm that inherits the base row's
  // folded unity is right only when the two rates agree: 14 copies solve at 44100 (fold 0) but slot 0's +1
  // copy solves at 28000 (fold -8 +14), so it is the one visible case of that mistake.
  std::printf("  [copies] idx baseSlot octave rateHz\n");
  for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
    const AkaoArticulation& art = bank->articulations[i];
    if (art.octaveCopyOf < 0) continue;
    const std::size_t baseSlot =
        static_cast<std::size_t>(bank->articulations[static_cast<std::size_t>(art.octaveCopyOf)]
                                     .sourceDirSlot);
    std::printf("  [copies] %2zu base %zu octave %u rate %6u\n", i, baseSlot,
                static_cast<unsigned>(art.octaveShift), static_cast<unsigned>(art.storedRateHz));
  }
  // THE MESEN CROSS-CHECK, IN AUDIBLE TERMS. The live registers are compared through the row's stored rate,
  // because that is what the user hears and what this bank originally got wrong.
  const auto checkAudibleRegister = [&](int slot, int key, double hardware, double toleranceCents) {
    const AkaoArticulation& art = *facts.base[static_cast<std::size_t>(slot)];
    const double audible = audibleRegisterFor(key, art);
    const double cents = centsBetween(audible, hardware);
    check(std::fabs(cents) <= toleranceCents,
          "CT slot " + std::to_string(slot) + ": key " + std::to_string(key) +
              " plays at audible register " + std::to_string(audible) + ", hardware " +
              std::to_string(hardware) + " (within tolerance)");
    std::printf("  slot %d key %d: audible register %.1f vs hardware %.0f (%.1f cents; row stored %u Hz)\n",
                slot, key, audible, hardware, cents, static_cast<unsigned>(art.storedRateHz));
  };
  checkAudibleRegister(5, 79, 10832.0, 30.0);  // effect 0x88
  checkAudibleRegister(2, 72, 4280.0, 10.0);   // effect 0x4B voice 0, SRCN 2
  checkAudibleRegister(6, 83, 10088.0, 10.0);  // effect 0x4B voice 1, SRCN 6
  // THE LAW ACROSS THE ROWS: for each slot, the word-law register for three keys must come back out of the
  // bank row's audible pitch (this is the check that is 413.6 cents off on the no-fold bank).
  for (std::size_t slot = 0; slot < 9; ++slot) {
    const AkaoArticulation& art = *facts.base[slot];
    for (const int offset : {0, 7, 12}) {
      const int key = kPinnedTuningUnity[slot] + offset;
      const double hardware = 4096.0 *
                              std::pow(2.0, (static_cast<double>(key) - kPinnedTuningUnity[slot]) / 12.0) *
                              std::pow(2.0, kPinnedTuningCents[slot] / 1200.0);
      const double cents = centsBetween(audibleRegisterFor(key, art), hardware);
      check(std::fabs(cents) <= 25.0,
            "CT slot " + std::to_string(slot) + " key " + std::to_string(key) +
                ": the bank row's audible pitch is the hardware word law (off " +
                std::to_string(cents) + " cents)");
    }
  }
  // THE FALSIFIABLE NO-FOLD BANK: the word applied without the fold, which is what shipped. It plays every
  // 56000 Hz row 413.6 cents flat and every 28000 Hz row 786 cents sharp -- and Cursor (slot 2, note key 77)
  // is one of the flat ones: 4501.5 audible against the hardware's 5716.2.
  {
    const AkaoArticulation& art = *facts.base[2];
    AkaoArticulation wordOnly;
    wordOnly.unityKey = kPinnedTuningUnity[2];
    wordOnly.fineTuneCents = kPinnedTuningCents[2];
    wordOnly.storedRateHz = art.storedRateHz;
    // The audible pitch the word-only (no-fold) row produces, against the hardware register the word law
    // describes: both are "register units", so their ratio is the error the user hears.
    const double noFold = audibleRegisterFor(77, wordOnly);
    const double wordHardware = pitchRegisterFor(77, wordOnly);
    const double cents = centsBetween(noFold, wordHardware);
    check(cents <= -380.0 && cents >= -450.0,
          "the NO-FOLD bank (word only, 56000 Hz storage) is 413.6 cents flat: Cursor's defect");
    check(std::fabs(audibleRegisterFor(77, art) - 5716.2) <= 2.0,
          "the FOLDED slot-2 row plays Cursor's key-77 note at the hardware's 5716 register");
    std::printf("  Cursor (slot 2, key 77): no-fold audible %.1f, folded audible %.1f, hardware %.1f "
                "(the fold recovers %.1f cents)\n", noFold, audibleRegisterFor(77, art), wordHardware,
                -cents);
    const AkaoArticulation& slot0 = *facts.base[0];
    AkaoArticulation wordOnly0;
    wordOnly0.unityKey = kPinnedTuningUnity[0];
    wordOnly0.fineTuneCents = kPinnedTuningCents[0];
    wordOnly0.storedRateHz = slot0.storedRateHz;
    const double noFoldSlot0 = audibleRegisterFor(kPinnedTuningUnity[0] + 7, wordOnly0);
    const double slot0Cents = centsBetween(noFoldSlot0,
                                           pitchRegisterFor(kPinnedTuningUnity[0] + 7, wordOnly0));
    check(slot0Cents >= 520.0 && slot0Cents <= 600.0,
          "the NO-FOLD bank is ~555 cents SHARP on the 32000 Hz slot 0 (per-row rate differences matter; "
          "was 786 on the pre-period-fix 28000 solve)");
  }
  // THE DEFAULT PROGRAM IS SLOT 2 (17 effects never issue $DC; hardware plays SRCN 2 for 0x4B and 0xFE).
  const std::size_t slot2Row =
      static_cast<std::size_t>(facts.base[2] - bank->articulations.data());
  check(bank->programMap.size() > 2 && bank->programMap[2] >= 0 &&
            static_cast<std::size_t>(bank->programMap[2]) == slot2Row,
        "the default program 2 maps to the slot-2 base row");
  checkEq(static_cast<long long>(bank->articulationForProgram(2)), static_cast<long long>(slot2Row),
          "articulationForProgram(2) resolves the default-program row to slot 2");
  checkEq(static_cast<long long>(facts.base[2]->sourceDirSlot), 2,
          "the default-program row's sourceDirSlot is 2 (not 0)");
  check(detail.find("tuned by the driver's ARAM $1F00 words") != std::string::npos,
        "the bank's detail line reports the per-slot tuning words");
}

// Build one bank and check it, returning the copy count for the report.
std::size_t runBank(const std::string& driverId, std::span<const std::uint8_t> rom,
                    const std::vector<ExpectedRow>& expected, const std::string& game,
                    std::size_t expectedLooped, std::size_t expectedOneShot,
                    std::size_t expectedCopies, std::size_t expectedPwm,
                    const std::string& detailNeedle) {
  std::printf("\n[C] the resident-SFX bank for %s\n", game.c_str());
  std::string detail;
  const std::shared_ptr<const AkaoBank> bank = buildSnesResidentSfxBankForImport(driverId, rom, &detail);
  check(bank != nullptr, game + ": the resident SFX bank is built");
  if (bank == nullptr) {
    std::printf("  detail: %s\n", detail.c_str());
    return 0;
  }
  std::printf("  detail: %s\n", detail.c_str());
  check(detail.find("resident") != std::string::npos, game + ": the detail names the resident source");
  if (!detailNeedle.empty()) {
    check(detail.find(detailNeedle) != std::string::npos,
          game + ": the detail names \"" + detailNeedle + "\"");
  }
  check(!bank->samples.empty(), game + ": the bank carries sample bytes");
  std::size_t loopedRows = 0;
  std::size_t oneShotRows = 0;
  const std::size_t copies = checkResidentBank(*bank, expected, game, &loopedRows, &oneShotRows);
  checkEq(static_cast<long long>(loopedRows), static_cast<long long>(expectedLooped),
          game + ": looped base rows");
  checkEq(static_cast<long long>(oneShotRows), static_cast<long long>(expectedOneShot),
          game + ": one-shot base rows");
  checkEq(static_cast<long long>(copies), static_cast<long long>(expectedCopies),
          game + ": octave copies (the pitch-range policy the resident bank appends)");
  const ResidentBankFacts facts = census(*bank);
  checkEq(static_cast<long long>(facts.pwm.size()), static_cast<long long>(expectedPwm),
          game + ": PWM pulse rows (DIR slot 16)");
  checkEq(static_cast<long long>(expectedPwm != 0), static_cast<long long>(bank->pwmPulse.has_value()),
          game + ": the PwmPulse animation law is present exactly when the PWM row is");
  if (expectedPwm != 0) {
    check(detail.find("PWM row") != std::string::npos, game + ": the detail reports the PWM row");
  }
  checkEq(static_cast<long long>(bank->articulations.size()),
          static_cast<long long>(facts.base.size() + copies + facts.pwm.size()),
          game + ": the bank's total is base + copies + PWM");
  std::printf("  %s: %zu base row(s) = %zu looped + %zu one-shot, %zu octave copy(ies), %zu PWM row(s)\n",
              game.c_str(), facts.base.size(), loopedRows, oneShotRows, copies, facts.pwm.size());
  return copies;
}

// ---- THE CT EFFECT PLAYER APPLIES THE FIRST SLIDE STEP AT KEY-ON (docs/135 section 1, measured) ----------
//
// Effect 0x00 "Cursor selection": the 00.spc oracle saves KON=`0x80` PENDING on voice 7 with PITCH=7,030, and
// the from-t0 capture says voice 7 is the only voice that sounds and its first audible pitch is 7,030. The
// decoded note's own base is 5,716 (slot 2's measured tuning word at key 77), and 7,030 - 5,716 is exactly
// one step of the effect's `$C8 (12,+24)` register slide. Starting at the base made the effect's first tick
// ~3.6 semitones flat (the user's "still sounds pitched downward" after the stored-rate fold), so the model
// carries the fact and the Player applies the first step on the note-on frame.
//
// BOTH HALVES ARE CHECKED WITH A CONTROL: without the flag the same Player puts the first slide cue at
// value 0 (the bare transpose), which is the pre-fix behaviour, so a build that drops the flag or the
// Player's pre-step branch fails these checks.
std::pair<std::uint64_t, int> firstPitchSlideCue(const akseq::codec::akao::Sequence& sequence) {
  using akseq::play::Player;
  akseq::play::PlayerOptions options{};
  options.sampleRate = 48000;
  options.snesAdditivePitchSlide = true;
  options.pitchRange = akseq::play::PitchRange::WrapSnes;
  Player player(sequence, options);
  player.startCueTrace();
  std::vector<std::int16_t> buffer(4800 * 2, 0);
  player.render(buffer.data(), 4800);
  Player::CueRecord records[256];
  std::uint64_t next = 0;
  std::uint64_t skipped = 0;
  const std::size_t count = player.peekCues(0, records, 256, &next, &skipped);
  for (std::size_t i = 0; i < count; ++i) {
    if (std::string(akseq::play::cueKindName(records[i].kind)) == "PitchSlide") {
      return {records[i].frame, records[i].a};
    }
  }
  return {~std::uint64_t{0}, 0};
}

void checkCursorSlideStartsAtKeyOn(const std::vector<std::uint8_t>& ct) {
  const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(ct);
  check(driver != nullptr && driver->decodeRomSoundEffect != nullptr,
        "CT SFX: the driver exposes a sound-effect decoder");
  if (driver == nullptr || driver->decodeRomSoundEffect == nullptr) return;
  akseq::codec::snes::SnesImportOptions importOptions{};
  auto decoded = driver->decodeRomSoundEffect(ct, 0, importOptions);
  check(decoded.ok(), std::string("CT effect 0x00 decodes: ") +
                          (decoded.ok() ? "" : decoded.error.detail));
  if (!decoded.ok()) return;
  const akseq::codec::akao::Sequence& sequence = decoded.value;
  check(sequence.snesSfxFirstSlideAtKeyOn,
        "CT effect 0x00: the decoder marks the effect player's slide-at-key-on");
  check(!sequence.driverPitchSlides.empty(),
        "CT effect 0x00: the decoder records a driver-space slide for the pre-step");
  const std::vector<std::int32_t> series = akseq::play::snesAdditiveSlideSeries(24, 12);
  check(!series.empty(), "the additive slide law has an entry for length 12");
  const auto first = firstPitchSlideCue(sequence);
  check(first.first == 0, "CT effect 0x00: the first slide cue is on the note-on frame (got frame " +
                              std::to_string(first.first) + ")");
  check(!series.empty() && std::abs(first.second - series.front()) <= 2,
        "CT effect 0x00: the first slide cue carries STEP 1 (" + std::to_string(series.front()) +
            " units, got " + std::to_string(first.second) + ")");
  // THE CONTROL: with the flag cleared the same Player's first cue is the bare transpose (0) - the pre-fix
  // behaviour. This makes the two checks above falsifiable: drop the flag or the Player branch and they fail.
  akseq::codec::akao::Sequence control = sequence;
  control.snesSfxFirstSlideAtKeyOn = false;
  const auto before = firstPitchSlideCue(control);
  check(before.first == 0 && std::abs(before.second) <= 2,
        "control: without the flag the first slide cue is the bare transpose (got " +
            std::to_string(before.second) + ")");
}

}  // namespace

int main() {
  bool haveCt = false;
  bool haveFf4 = false;
  bool haveFf5 = false;
  bool haveFf6 = false;
  const std::vector<std::uint8_t> ct =
      readFile(std::string(AKSEQ_CTSNES_DIR) + "/Chrono Trigger (USA).sfc", haveCt);
  const std::vector<std::uint8_t> ff4 =
      readFile(std::string(AKSEQ_FF4SNES_DIR) + "/Final Fantasy IV (Japan).sfc", haveFf4);
  const std::vector<std::uint8_t> ff5 =
      readFile(std::string(AKSEQ_FF5SNES_DIR) + "/Final Fantasy V (Japan).sfc", haveFf5);
  const std::vector<std::uint8_t> ff6 =
      readFile(std::string(AKSEQ_FF6SNES_DIR) + "/Final Fantasy VI (Japan).sfc", haveFf6);
  if (!haveCt || !haveFf4 || !haveFf5 || !haveFf6) {
    std::printf("ct_sfx_samples: SKIPPED - fixture ROM(s) not found:\n");
    if (!haveCt) std::printf("  missing: %s/Chrono Trigger (USA).sfc\n", AKSEQ_CTSNES_DIR);
    if (!haveFf4) std::printf("  missing: %s/Final Fantasy IV (Japan).sfc\n", AKSEQ_FF4SNES_DIR);
    if (!haveFf5) std::printf("  missing: %s/Final Fantasy V (Japan).sfc\n", AKSEQ_FF5SNES_DIR);
    if (!haveFf6) std::printf("  missing: %s/Final Fantasy VI (Japan).sfc\n", AKSEQ_FF6SNES_DIR);
    std::printf("ct_sfx_samples: a skip is not a pass.\n");
    return 3;  // CTest maps 3 to SKIPPED via SKIP_RETURN_CODE
  }

  std::printf("ct_sfx_samples: CT %zu bytes, FF4 %zu, FF5 %zu, FF6 %zu\n", ct.size(), ff4.size(),
              ff5.size(), ff6.size());
  checkGeneratedTable(ct, ff6);
  checkLibraryPolicyRetained();

  // ---- the CT resident bank: nine base rows, all looped by the cartridge's END bits --------------
  std::vector<ExpectedRow> ctRows;
  for (std::size_t slot = 0; slot < akseq::codec::snes::kCtSfxSampleCount; ++slot) {
    const CtSfxSample& row = akseq::codec::snes::kCtSfxSamples[slot];
    ctRows.push_back(ExpectedRow{row.romAddress, row.lengthBytes, row.loopOffsetBytes,
                                 row.hasLoop != 0});
  }
  runBank("ff6", ct, ctRows, "Chrono Trigger", 9, 0, 15, 1, "Chrono Trigger resident SFX bank");
  checkCtIdAlias(ct);
  checkCtTuningAndDefault(ct);
  checkCtPwmMatchesMusicBank(ct);
  checkCtTamperRefusal(ct);
  checkCursorSlideStartsAtKeyOn(ct);
  // The CT bank is the nine base rows + their 15 octave copies + one PWM row = 25 articulations; the four
  // rows the copies of slots 6-8 cannot reach (their program would be >= 18) are why copies is 15, not 18.
  {
    std::string detail;
    const std::shared_ptr<const AkaoBank> bank =
        buildSnesResidentSfxBankForImport("ct", ct, &detail);
    check(bank != nullptr, "the CT bank is rebuilt for the 25-row pin");
    if (bank != nullptr) {
      checkEq(static_cast<long long>(bank->articulations.size()), 25,
              "the CT resident bank has 25 articulations (9 base + 15 copies + 1 PWM)");
      const ResidentBankFacts facts = census(*bank);
      checkEq(static_cast<long long>(facts.base.size()), 9, "of which 9 are base rows");
      checkEq(static_cast<long long>(facts.copies), 15, "of which 15 are octave copies");
      checkEq(static_cast<long long>(facts.pwm.size()), 1, "of which 1 is the PWM row");
    }
  }

  // ---- FF4: the boot DIR's rows. Slots 0-5 loop with the DIR's interior loop words; the 7th DIR entry
  //      (slot 6, start $CBE1) is a real 1,044-byte one-shot whose END block says LOOP=0, at ROM 0x0219ED.
  //      It was silently DROPPED until 2026-10-22 because the builder's length walk was capped at 64 BRR
  //      blocks (576 bytes); docs/127 section 8's "six rows" statement came from that cap (corrected in
  //      docs/131, not here). Sustained FF4 effects 0x7C/0x7D select program 6, so the row matters.
  {
    constexpr std::uint32_t kDirRom = 0x021858;
    constexpr std::uint32_t kPayloadRom = 0x02187C;
    constexpr std::uint16_t kFirstStart = 0xCA70;
    std::vector<ExpectedRow> rows;
    for (std::size_t slot = 0; slot < 8; ++slot) {
      const std::uint16_t start = static_cast<std::uint16_t>(readLe16(ff4, kDirRom + 4u * slot));
      const std::uint16_t loop = static_cast<std::uint16_t>(readLe16(ff4, kDirRom + 4u * slot + 2u));
      if (start == 0 || start == 0xFFFFu) break;
      const std::uint32_t romAt = kPayloadRom + static_cast<std::uint32_t>(start - kFirstStart);
      std::uint8_t endHeader = 0;
      const std::uint32_t length = walkBrrLength(ff4, romAt, &endHeader);
      rows.push_back(ExpectedRow{romAt, length, static_cast<std::uint32_t>(loop - start),
                                 (endHeader & 0x02u) != 0u});
    }
    checkEq(static_cast<long long>(rows.size()), 7, "FF4: the seven boot DIR rows are walked");
    checkEq(static_cast<long long>(rows.back().lengthBytes), 1044,
            "FF4 slot 6 is the 1,044-byte sample the old 576-byte walk cap dropped");
    check(!rows.back().looped, "FF4 slot 6 is a one-shot (its END block says LOOP=0)");
    std::printf("\n[D] FF4: the boot DIR's rows, including slot 6 (the 576-byte cap's victim)\n");
    runBank("ff4", ff4, rows, "FF4", 6, 1, 13, 0, "FF4 resident boot SFX bank");
  }

  // ---- FF5: ALL EIGHT rows are loops in the cartridge; six of them loop AT their start. The old
  //      `loopOffset != 0` rule marked exactly those six one-shot: this section is the falsifiable check.
  {
    constexpr std::uint32_t kPayloadRom = 0x041E41;
    static constexpr std::uint16_t kStarts[8] = {0x4800, 0x4824, 0x4848, 0x486C,
                                                 0x48AB, 0x48D8, 0x48EA, 0x48FC};
    static constexpr std::uint16_t kLoops[8] = {0x4800, 0x4824, 0x4848, 0x4887,
                                                0x48C6, 0x48D8, 0x48EA, 0x48FC};
    std::vector<ExpectedRow> rows;
    std::size_t oldRuleOneShots = 0;
    for (std::size_t slot = 0; slot < 8; ++slot) {
      const std::uint32_t romAt = kPayloadRom + (kStarts[slot] - kStarts[0]);
      std::uint8_t endHeader = 0;
      const std::uint32_t length = walkBrrLength(ff5, romAt, &endHeader);
      const std::uint32_t loopOffset = kLoops[slot] - kStarts[slot];
      if (loopOffset == 0) ++oldRuleOneShots;
      check((endHeader & 0x02u) != 0u,
            "FF5 slot " + std::to_string(slot) + ": the cartridge END block says LOOP=1");
      rows.push_back(ExpectedRow{romAt, length, loopOffset, (endHeader & 0x02u) != 0u});
    }
    checkEq(static_cast<long long>(oldRuleOneShots), 6,
            "FF5: the OLD `loopOffset != 0` rule would call six cartridge loops one-shots");
    std::printf("\n[E] FF5: the DIR's rows - falsifiable check: %zu loop-at-start row(s) the old rule "
                "would have made one-shot\n", oldRuleOneShots);
    runBank("ff5", ff5, rows, "FF5", 8, 0, 14, 0, "FF5 resident SFX bank");
  }

  // ---- FF6: the ROM's own DIR table at 0x052018 + the resident blob at 0x051EC9 ------------------
  {
    constexpr std::uint32_t kDirRom = 0x052018;
    constexpr std::uint32_t kPayloadRom = 0x051EC9;
    std::vector<ExpectedRow> rows;
    std::uint32_t at = kPayloadRom;
    for (std::size_t slot = 0; slot < 8; ++slot) {
      const std::uint16_t start = static_cast<std::uint16_t>(readLe16(ff6, kDirRom + 4u * slot));
      const std::uint16_t loop = static_cast<std::uint16_t>(readLe16(ff6, kDirRom + 4u * slot + 2u));
      std::uint8_t endHeader = 0;
      const std::uint32_t length = walkBrrLength(ff6, at, &endHeader);
      check((endHeader & 0x02u) != 0u,
            "FF6 slot " + std::to_string(slot) + ": the cartridge END block says LOOP=1");
      rows.push_back(ExpectedRow{at, length, static_cast<std::uint32_t>(loop - start),
                                 (endHeader & 0x02u) != 0u});
      at += length;
    }
    std::printf("\n[F] FF6: the cartridge DIR at ROM 0x052018 + resident blob at 0x051EC9\n");
    runBank("ff6", ff6, rows, "FF6", 8, 0, 14, 0, "FF6 resident SFX bank");
  }

  if (g_failures == 0) {
    std::printf("\nct_sfx_samples: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("\nct_sfx_samples: FAIL - %d of %d checks failed\n", g_failures, g_checks);
  return 1;
}
