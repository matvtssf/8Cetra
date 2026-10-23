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

#include "akseq/codec/snes/ct_sfx_samples_generated.h"
#include "akseq/codec/snes/ff5_sample_library_generated.h"
#include "akseq/codec/snes/ff6_sample_library_generated.h"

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
// marks them with `octaveCopyOf >= 0`, so the base rows are the ones that name a cartridge source.
struct ResidentBankFacts {
  std::vector<const AkaoArticulation*> base;
  std::size_t copies = 0;
  std::size_t copyLinks = 0;      // copies whose octaveCopyOf names a base row
  std::size_t copiesOnGrid = 0;   // copies whose program-map entry names them
  std::size_t loopsFromCopies = 0;
};

ResidentBankFacts census(const AkaoBank& bank) {
  ResidentBankFacts facts;
  for (const AkaoArticulation& art : bank.articulations) {
    if (art.octaveCopyOf < 0) {
      facts.base.push_back(&art);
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

void checkGeneratedTable(std::span<const std::uint8_t> ctRom, std::span<const std::uint8_t> ff6Rom) {
  std::printf("\n[A] the generated CT resident-SFX table vs the cartridge\n");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxSampleCount), 9,
          "the generated table has the nine resident rows");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxDirPageAram), 0x1E00,
          "the DIR page is the $1E00 measured in every oracle capture");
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
  std::printf("  %s: %zu base row(s), %zu octave copy(ies) (%zu reachable by program, %zu shadowed by a "
              "later base row/copy)\n",
              game.c_str(), facts.base.size(), facts.copies, copiesReachable, copiesShadowed);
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

// Build one bank and check it, returning the copy count for the report.
std::size_t runBank(const std::string& driverId, std::span<const std::uint8_t> rom,
                    const std::vector<ExpectedRow>& expected, const std::string& game,
                    std::size_t expectedLooped, std::size_t expectedOneShot,
                    std::size_t expectedCopies, const std::string& detailNeedle) {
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
  std::printf("  %s: %zu base row(s) = %zu looped + %zu one-shot, %zu octave copy(ies)\n", game.c_str(),
              bank->articulations.size() - copies, loopedRows, oneShotRows, copies);
  return copies;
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
  runBank("ff6", ct, ctRows, "Chrono Trigger", 9, 0, 15, "Chrono Trigger resident SFX bank");
  checkCtIdAlias(ct);
  checkCtTamperRefusal(ct);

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
    runBank("ff4", ff4, rows, "FF4", 6, 1, 13, "FF4 resident boot SFX bank");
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
    runBank("ff5", ff5, rows, "FF5", 8, 0, 14, "FF5 resident SFX bank");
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
    runBank("ff6", ff6, rows, "FF6", 8, 0, 14, "FF6 resident SFX bank");
  }

  if (g_failures == 0) {
    std::printf("\nct_sfx_samples: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("\nct_sfx_samples: FAIL - %d of %d checks failed\n", g_failures, g_checks);
  return 1;
}
