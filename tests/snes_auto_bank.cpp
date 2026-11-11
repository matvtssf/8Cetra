// THE SAMPLE BANK OF A GAME THIS BUILD HAS NO LIBRARY FOR -- the extractor and the auto bank, checked
// against a synthetic image, a synthetic snapshot, and the real cartridges in this tree.
//
// WHY THIS EXISTS. The reported defect was "non-FF music does load, but the samples don't import". The fix is
// generic by construction, so its gate has to be generic too: a check that only ever looked at FF7's or FF6's
// data would prove nothing about a game this tree has never seen.
//
// WHAT EACH SECTION EARNS, and what it would do if the code were wrong:
//
//   [1] A SYNTHETIC CARTRIDGE built here from known bytes. The extractor must find exactly the records this
//       test wrote, at the offset it wrote them, and must NOT find the lone decoy record. If the chain rule or
//       the END-flag rule were dropped, the decoy would appear or junk records would.
//   [2] A SYNTHETIC SNAPSHOT with a DSP directory this test wrote. The loop point and loop flags must come out
//       as the directory states them -- the one route where no choice is made. A regression to guessing would
//       show as a wrong loop offset.
//   [3] THE REAL IMAGES, calibrated: FF4's cartridge holds 22 instruments and the extractor must recover 22;
//       FF6 holds 63 per-song records in its packed chain (docs/49 section 2.1) and the extractor must recover
//       them; Chrono Trigger -- the non-FF fixture -- must yield one packed bank with tens of records, and the
//       auto bank built from it must be playable (articulations, samples, names, loops inside the section).
//   [4] THE BANK THE APPLICATION ACTUALLY LOADS. `buildSnesAutoBankForImport` is what the import path calls;
//       it is exercised end to end here, including the no-program-map contract and the `Sample NN` names the
//       instrument list shows.
//
// SKIP_RETURN_CODE 3 only when NO fixture is present; a partial set still runs what it can.
#include "akseq/codec/snes/snes_brr_bank.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace akseq;

#ifndef AKSEQ_FF4_DIR
#define AKSEQ_FF4_DIR "FF4SNES"
#endif
#ifndef AKSEQ_FF5_DIR
#define AKSEQ_FF5_DIR "FF5SNES"
#endif
#ifndef AKSEQ_FF6_DIR
#define AKSEQ_FF6_DIR "FF6SNES"
#endif

static int failures = 0;
static int checks = 0;

static void check(bool ok, const std::string& what) {
  ++checks;
  if (ok) return;
  ++failures;
  std::printf("FAIL  %s\n", what.c_str());
}

static std::vector<std::uint8_t> readFile(const std::string& path, bool* ok) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(f),
                                   std::istreambuf_iterator<char>());
}

namespace {

// A BRR block with a legal shift/filter and the given END/LOOP flags. The payload is a deterministic ramp so
// adjacent samples differ -- an all-zero block would make the loop-seam heuristic's baseline degenerate.
void writeBrrBlock(std::vector<std::uint8_t>& out, bool end, bool loop, std::uint8_t seed) {
  const std::uint8_t header = static_cast<std::uint8_t>((end ? 0x01u : 0u) | (loop ? 0x02u : 0u));
  out.push_back(header);
  for (int b = 0; b < 8; ++b) {
    const std::uint8_t value = static_cast<std::uint8_t>((seed * 37u + static_cast<unsigned>(b) * 13u) & 0x7Fu);
    out.push_back(value);
  }
}

// One packed record: u16 length, then `blocks` BRR blocks, the last carrying END (and LOOP when asked).
void appendRecord(std::vector<std::uint8_t>& image, int blocks, bool loop, std::uint8_t seed) {
  const std::uint32_t length = static_cast<std::uint32_t>(blocks) * 9u;
  image.push_back(static_cast<std::uint8_t>(length & 0xFFu));
  image.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFFu));
  for (int b = 0; b < blocks; ++b) {
    writeBrrBlock(image, b + 1 == blocks, loop && (b + 1 == blocks), static_cast<std::uint8_t>(seed + b));
  }
}

std::vector<std::uint8_t> syntheticCartridge(std::size_t size, std::size_t bankOffset, int records,
                                             std::size_t decoyOffset) {
  // ZERO FILLER, DELIBERATELY. A non-zero filler would risk a coincidental chain of its own and turn the
  // counts below into a statement about the filler; with zeros, every sample this test finds is one it wrote.
  std::vector<std::uint8_t> image(size, 0);
  std::vector<std::uint8_t> packed;
  for (int i = 0; i < records; ++i) {
    appendRecord(packed, 6 + i, (i % 2) == 0, static_cast<std::uint8_t>(i + 1));
  }
  std::memcpy(image.data() + bankOffset, packed.data(), packed.size());
  // THE DECOY: one valid record, alone. The chain rule is what must reject it; a scan that accepted any
  // valid-looking record would read this as an instrument.
  if (decoyOffset + 64 < image.size()) {
    std::vector<std::uint8_t> decoy;
    appendRecord(decoy, 12, true, 0x5Au);
    std::memcpy(image.data() + decoyOffset, decoy.data(), decoy.size());
  }
  return image;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string ff4Dir = argc > 1 ? argv[1] : AKSEQ_FF4_DIR;
  const std::string ff5Dir = argc > 2 ? argv[2] : AKSEQ_FF5_DIR;
  const std::string ff6Dir = argc > 3 ? argv[3] : AKSEQ_FF6_DIR;
  bool anyFixture = false;
  bool ok = false;

  // ===========================================================================
  // [1] THE SYNTHETIC CARTRIDGE: THE EXTRACTOR FINDS WHAT WAS WRITTEN AND NOTHING ELSE
  // ===========================================================================
  std::printf("=== [1] a synthetic cartridge ===\n");
  {
    constexpr int kRecords = 6;
    constexpr std::size_t kBank = 0x40000;
    constexpr std::size_t kDecoy = 0x90000;
    const auto image = syntheticCartridge(0x100000, kBank, kRecords, kDecoy);
    const auto bank = codec::snes::extractSnesBrrBankFromRom(image);
    check(bank.samples.size() == static_cast<std::size_t>(kRecords),
          "the six-record chain is found (" + std::to_string(bank.samples.size()) + " samples)");
    check(!bank.samples.empty() && bank.samples.front().offset == kBank + 2u,
          "the first sample's payload is at the offset the test wrote");
    check(!bank.samples.empty() && bank.samples.front().lengthBytes == 6u * 9u,
          "the first sample's length is the record's own length");
    check(bank.firstOffset == kBank, "the region starts at the chain");
    check(bank.runCount >= 1, "the region is anchored by at least one multi-record run");

    // THE DECOY MUST NOT APPEAR. Every sample's payload must lie inside the written bank.
    bool decoyAbsent = true;
    for (const auto& s : bank.samples) {
      if (s.offset >= kDecoy && s.offset < kDecoy + 0x100u) decoyAbsent = false;
    }
    check(decoyAbsent, "the lone decoy record is NOT read as a sample (the chain rule)");

    // THE FLAGS AND LENGTHS ARE THE WRITTEN ONES: even seeds loop, odd do not.
    bool flagsOk = true;
    for (std::size_t i = 0; i < bank.samples.size(); ++i) {
      if ((bank.samples[i].hasLoop != 0) != ((i % 2) == 0)) flagsOk = false;
      if (bank.samples[i].loopIsRecorded != 0) flagsOk = false;  // a cartridge record carries no loop point
    }
    check(flagsOk, "the END block's loop flag is what decides, and no loop point is claimed from the record");

    // AN IMAGE WITH NO PACKED CHAIN IS REFUSED, not mined for coincidences.
    std::vector<std::uint8_t> noBank(0x100000, 0);
    for (std::size_t i = 0; i < noBank.size(); ++i) noBank[i] = static_cast<std::uint8_t>(i * 31u);
    const auto none = codec::snes::extractSnesBrrBankFromRom(noBank);
    check(none.samples.empty(), "an image with no packed chain yields no samples");

    // A SINGLE valid record is not a chain, so it is not a bank.
    auto lone = syntheticCartridge(0x100000, kBank, 1, kDecoy);
    const auto loneBank = codec::snes::extractSnesBrrBankFromRom(lone);
    check(loneBank.samples.empty(), "a lone valid record is refused (a bank needs a run, not a coincidence)");
  }

  // ===========================================================================
  // [2] THE SYNTHETIC SNAPSHOT: THE DIRECTORY DECIDES THE LOOP, WHICH IS THE ONE PLACE THIS FEATURE DOES NOT GUESS
  // ===========================================================================
  std::printf("=== [2] a synthetic .spc snapshot ===\n");
  {
    constexpr std::size_t kAramOffset = 0x100;
    constexpr std::size_t kDspOffset = 0x10100;
    constexpr std::size_t kDirBase = 0x2000;
    constexpr std::size_t kFirstSample = 0x3000;
    std::vector<std::uint8_t> spc(0x10180, 0);
    auto aram = [&](std::size_t at) -> std::uint8_t& { return spc[kAramOffset + at]; };
    // The S-DSP's DIR register names the page.
    spc[kDspOffset + 0x5D] = static_cast<std::uint8_t>(kDirBase >> 8);

    constexpr int kSamples = 6;
    std::size_t cursor = kFirstSample;
    for (int i = 0; i < kSamples; ++i) {
      const int blocks = 8 + i;
      const std::size_t start = cursor;
      for (int b = 0; b < blocks; ++b) {
        const bool end = b + 1 == blocks;
        spc[kAramOffset + cursor] = static_cast<std::uint8_t>((end ? 1u : 0u) | (end ? 2u : 0u));
        for (int k = 1; k < 9; ++k) {
          spc[kAramOffset + cursor + static_cast<std::size_t>(k)] =
              static_cast<std::uint8_t>((static_cast<unsigned>(i) * 41u + static_cast<unsigned>(cursor + k)) & 0x7Fu);
        }
        cursor += 9;
      }
      const std::size_t end = cursor;
      // EVEN SAMPLES LOOP INTERIOR, ODD ARE ONE-SHOTS (`loop == start`, the FF5/FF6 convention).
      std::uint16_t startW = static_cast<std::uint16_t>(start);
      std::uint16_t loopW = static_cast<std::uint16_t>((i % 2) == 0 ? start + 32 : start);
      const std::size_t entry = kDirBase + static_cast<std::size_t>(i) * 4u;
      aram(entry) = static_cast<std::uint8_t>(startW & 0xFFu);
      aram(entry + 1) = static_cast<std::uint8_t>(startW >> 8);
      aram(entry + 2) = static_cast<std::uint8_t>(loopW & 0xFFu);
      aram(entry + 3) = static_cast<std::uint8_t>(loopW >> 8);
      (void)end;
    }
    const auto bank = codec::snes::extractSnesBrrBankFromSpc(spc);
    check(bank.samples.size() == static_cast<std::size_t>(kSamples),
          "the snapshot's directory yields one sample per distinct start (" +
              std::to_string(bank.samples.size()) + ")");
    bool loopsOk = bank.samples.size() == static_cast<std::size_t>(kSamples);
    for (std::size_t i = 0; loopsOk && i < bank.samples.size(); ++i) {
      const bool looped = (i % 2) == 0;
      if ((bank.samples[i].hasLoop != 0) != looped) loopsOk = false;
      if (looped && (bank.samples[i].loopIsRecorded == 0 || bank.samples[i].loopOffset != 32u)) loopsOk = false;
      if (!looped && bank.samples[i].hasLoop != 0) loopsOk = false;
    }
    check(loopsOk, "the directory's loop points and the loop==start convention come out exactly");

    // THE FF5 RESIDENT READING (2026-11-08): with `residentLoopAtStartLoops` the caller turns on for FF5,
    // the same odd samples -- `loop == start` WITH the repeat bit on their END block -- are loops of the
    // whole sample (offset 0), which is what the hardware replays; the interior loops are unchanged.
    const auto bankFf5 = codec::snes::extractSnesBrrBankFromSpc(spc, codec::snes::SpcDirectoryScope::PackedChain,
                                                                47u, /*residentLoopAtStartLoops=*/true);
    bool ff5LoopsOk = bankFf5.samples.size() == static_cast<std::size_t>(kSamples);
    for (std::size_t i = 0; ff5LoopsOk && i < bankFf5.samples.size(); ++i) {
      const std::size_t wantOffset = (i % 2) == 0 ? 32u : 0u;
      if (bankFf5.samples[i].hasLoop == 0 || bankFf5.samples[i].loopIsRecorded == 0 ||
          bankFf5.samples[i].loopOffset != wantOffset) {
        ff5LoopsOk = false;
      }
    }
    check(ff5LoopsOk, "with the FF5 resident flag, loop==start entries loop from 0 and interior loops hold");

    // AND THE BANK BUILT FROM IT: loop points recorded, so no row is counted as a chosen start.
    const auto autoBank = play::buildSnesAutoBankForImport({}, spc);
    check(autoBank != nullptr && autoBank->articulationCount() == static_cast<std::size_t>(kSamples),
          "the auto bank builds one articulation per snapshot sample");
  }

  // ===========================================================================
  // [2b] THE FF6 RESIDENT READING (docs/175 WP-A, 2026-11-11): the FF6 V4 snapshot's resident
  // slots (0..7) carry `loop == start` with the repeat bit on their END block -- measured today:
  // the spcplay oracle SUSTAINS 313 Last Dungeon's resident pads while our one-shot encode
  // blipped them (the sample's 64 samples play once, the ADPCM END|MUTE stops the voice, and the
  // envelope tail runs out in silence). The FF5 resident flag, turned on for the FF6 family.
  // ===========================================================================
  {
    const auto ff6Bytes = readFile(ff6Dir + "/313 Last Dungeon.spc", &ok);
    if (ok) {
      const auto parsed = codec::snes::SpcSnapshot::fromBytes(ff6Bytes);
      check(parsed.ok(), "the FF6 one-note-sweep fixture parses as a snapshot");
      if (parsed.ok()) {
        const auto off = codec::snes::extractSnesBrrBankFromSpc(
            ff6Bytes, codec::snes::SpcDirectoryScope::AllProgramSlots, 47u,
            /*residentLoopAtStartLoops=*/false);
        const auto on = codec::snes::extractSnesBrrBankFromSpc(
            ff6Bytes, codec::snes::SpcDirectoryScope::AllProgramSlots, 47u,
            /*residentLoopAtStartLoops=*/true);
        // AT LEAST ONE RESIDENT SLOT GAINS A LOOP-FROM-0 WITH THE FLAG: the failing state is the
        // flag changing nothing (the FF6 pads stay one-shot = the blips).
        std::size_t residentsOn = 0;
        std::size_t gained = 0;
        for (std::size_t i = 0; i < on.samples.size() && i < 8; ++i) {
          if (on.samples[i].hasLoop != 0 && on.samples[i].loopOffset == 0u) ++residentsOn;
          const bool offLooped = i < off.samples.size() && off.samples[i].hasLoop != 0;
          if (on.samples[i].hasLoop != 0 && on.samples[i].loopOffset == 0u && !offLooped) ++gained;
        }
        check(residentsOn >= 1 && gained >= 1,
              "with the FF6 resident flag, loop==start resident slots loop from 0 (" +
                  std::to_string(residentsOn) + " resident loop(s), " + std::to_string(gained) +
                  " gained over the default reading)");
      }
    }
  }

  // [2c] THE SHIPPED PATH ON THE REAL FIXTURE (docs/175 WP-A): the FF6 snapshot's slot bank must
  // encode the resident pads LOOPED -- their ADPCM final block carries END|REPEAT, not END|MUTE.
  // THE FAILING STATE: the resident rows' final block flag == 0x01 (END|MUTE), which is exactly
  // the user's "tones ... not looping and making blip sounds" on 313 Last Dungeon.
  {
    const auto ff6Bytes = readFile(ff6Dir + "/313 Last Dungeon.spc", &ok);
    if (ok) {
      const auto bank = play::buildSnesSpcSlotBankForImport(ff6Bytes, nullptr);
      check(bank != nullptr && !bank->empty(), "the FF6 313 slot bank builds");
      if (bank != nullptr && !bank->empty()) {
        std::size_t residentRows = 0;
        std::size_t residentLooped = 0;
        for (std::size_t a = 0; a < bank->articulations.size(); ++a) {
          const auto& art = bank->articulations[a];
          if (art.sourceDirSlot == 0xFFFF || art.sourceDirSlot > 7) continue;
          if (art.spuLoop != art.spuStart) continue;  // the loop==start shape
          ++residentRows;
          const std::uint32_t at = art.spuStart - bank->spuDest;
          std::uint32_t end = bank->spuDest + static_cast<std::uint32_t>(bank->samples.size());
          for (const auto& other : bank->articulations)
            if (other.spuStart > art.spuStart && other.spuStart < end) end = other.spuStart;
          std::uint8_t lastFlags = 0;
          if (end >= art.spuStart && end - art.spuStart >= 32 && at + (end - art.spuStart) <= bank->samples.size())
            lastFlags = bank->samples[at + (end - art.spuStart) - 16 + 1];
          if ((lastFlags & 2u) != 0u) ++residentLooped;
        }
        check(residentRows >= 2 && residentLooped == residentRows,
              "the FF6 resident pads' encoded streams carry END|REPEAT (" +
                  std::to_string(residentLooped) + " of " + std::to_string(residentRows) +
                  " loop==start resident rows looped -- a 0x01 last flag is the user's blip)");
      }
    }
  }

  // ===========================================================================
  // [3] THE REAL CARTRIDGES: THE EXTRACTION IS CALIBRATED, NOT PLAUSIBLE
  // ===========================================================================
  std::printf("=== [3] the real images ===\n");
  std::vector<std::uint8_t> ff4Rom;
  {
    ff4Rom = readFile(ff4Dir + "/Final Fantasy IV (Japan).sfc", &ok);
    if (ok) {
      anyFixture = true;
      const auto bank = codec::snes::extractSnesBrrBankFromRom(ff4Rom);
      // MEASURED (scratch/generic_bank/calib2.py): FF4's packed bank holds exactly 22 records, one per
      // instrument -- a count this test does not have to trust the comment for, because the cartridge's own
      // bridge table is the reference and it has 22 entries.
      check(bank.samples.size() == 22, "FF4 yields 22 samples (" + std::to_string(bank.samples.size()) + ")");
      check(bank.firstOffset >= 0x20000 && bank.firstOffset < 0x40000,
            "FF4's bank is in the cartridge's sound region");
    } else {
      std::printf("SKIP: FF4 ROM not found\n");
    }
  }
  std::vector<std::uint8_t> ff6Rom;
  {
    ff6Rom = readFile(ff6Dir + "/Final Fantasy VI (Japan).sfc", &ok);
    if (ok) {
      anyFixture = true;
      const auto bank = codec::snes::extractSnesBrrBankFromRom(ff6Rom);
      // docs/49 section 2.1: 63 per-song records from 0x054A35 to 0x085C7A. The residents (eight streams in
      // one blob before that chain) are deliberately not here: they are one record holding eight samples, and
      // FF6 has its own library builder anyway. What this establishes is that the generic scan recovers the
      // packed chain's full length.
      check(bank.samples.size() == 63, "FF6 yields its 63 per-song records (" +
                                           std::to_string(bank.samples.size()) + ")");
    } else {
      std::printf("SKIP: FF6 ROM not found\n");
    }
  }
  {
    const auto ctRom = readFile(ff6Dir + "/Chrono Trigger (USA).sfc", &ok);
    if (ok) {
      anyFixture = true;
      const auto bank = codec::snes::extractSnesBrrBankFromRom(ctRom);
      check(bank.samples.size() == 62, "Chrono Trigger yields 62 packed records (" +
                                           std::to_string(bank.samples.size()) + ")");
      // ONE region: the game's sample bank, not a scatter of coincidences.
      check(bank.runCount >= 1 && bank.firstOffset >= 0x70000 && bank.lastEnd <= 0xB0000,
            "CT's bank is one region in its sample area (0x" + std::to_string(bank.firstOffset) + "..)");
      std::size_t looped = 0;
      for (const auto& s : bank.samples) looped += s.hasLoop != 0 ? 1u : 0u;
      check(looped > 20 && looped < bank.samples.size(), "CT's records carry both loops and one-shots");

      // THE BANK THE IMPORT WOULD PLAY. Every articulation must point inside the written section, and the names
      // are the ones the instrument list shows.
      std::string autoDetail;
      const auto autoBank = play::buildSnesAutoBankForImport(ctRom, {}, &autoDetail);
      std::printf("  auto bank detail: %s\n", autoDetail.c_str());
      check(autoBank != nullptr, "the auto bank builds from the Chrono Trigger image");
      if (autoBank != nullptr) {
        check(autoBank->articulationCount() >= 55,
              "CT's auto bank has tens of articulations (" +
                  std::to_string(autoBank->articulationCount()) + ")");
        check(!autoBank->samples.empty() && autoBank->sampleSize == autoBank->samples.size(),
              "the bank carries a non-empty SPU-ADPCM section");
        check(autoBank->programMap.empty(), "the auto bank claims NO program -> sample map");
        check(autoBank->programMapIsPerSong, "the instrument list will show the library, not a song's map");
        bool insideSection = true;
        std::size_t named = 0;
        std::size_t loopedArts = 0;
        for (std::size_t i = 0; i < autoBank->articulationCount(); ++i) {
          const auto& art = autoBank->articulations[i];
          if (art.spuStart < autoBank->spuDest ||
              art.spuStart + 16u > autoBank->spuDest + autoBank->sampleSize) {
            insideSection = false;
          }
          if (!autoBank->nameForArticulation(i).empty()) ++named;
          if (art.spuLoop > art.spuStart) ++loopedArts;
        }
        check(insideSection, "every articulation's start is inside the bank's own SPU section");
        check(named == autoBank->articulationCount(), "every articulation is named (Sample NN)");
        check(autoBank->nameForArticulation(0) == "Sample 01", "the names carry the sample's own identity");
        check(loopedArts > 0, "some articulations loop");
        // THE PLAYER'S OWN RULE, not a map: a program resolves deterministically and in range.
        for (const std::int32_t program : {0, 33, 121, 200}) {
          const std::size_t art = autoBank->articulationForProgram(program);
          check(art < autoBank->articulationCount(),
                "program " + std::to_string(program) + " resolves inside the bank");
        }
      }
    } else {
      std::printf("SKIP: Chrono Trigger ROM not found\n");
    }
  }
  {
    const auto ff5Spc = readFile(ff5Dir + "/101 Ahead on our Way.spc", &ok);
    if (ok) {
      anyFixture = true;
      const auto bank = codec::snes::extractSnesBrrBankFromSpc(ff5Spc);
      // MEASURED (scratch/generic_bank/ff5_chain5.py): the packed chain in that snapshot is exactly the 18
      // samples its directory names -- 8 resident plus 10 per-song. The bounds are what matters: an unfiltered
      // walk of the same 256-slot page produced 37, because the unused slots point into the echo ring.
      check(bank.samples.size() == 18, "the FF5 snapshot yields its 18 chained samples (" +
                                           std::to_string(bank.samples.size()) + ")");
      bool recorded = true;
      for (const auto& s : bank.samples) {
        if (s.hasLoop != 0 && s.loopIsRecorded == 0) recorded = false;
      }
      check(recorded, "every loop point from a snapshot is recorded rather than chosen");
    } else {
      std::printf("SKIP: FF5 snapshot not found\n");
    }
  }

  std::printf("\n%d check(s), %d failure(s)\n", checks, failures);
  if (failures != 0) return 1;
  if (!anyFixture) {
    std::printf("SKIP: no cartridge or snapshot fixture found\n");
    return 3;
  }
  return 0;
}
