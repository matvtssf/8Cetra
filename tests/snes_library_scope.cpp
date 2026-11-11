// THE SCOPE OF WHAT A ROM IMPORT ACTUALLY BUILDS, AND HOW CLEAN ITS LOOPS ARE.
//
// WHY THIS EXISTS. The user's report was *"imported roms are only importing sample libraries from the songs
// that are opened, and NOT for the entire game like it should be"*, and the Lead measured it before any fix:
// over all 67 FF5 ROM songs the import bank held **9-15 articulations against a 40-row library**
// (34,128-78,864 bytes), while FF6 held **71 articulations / 413,504 bytes for every one of its 77 songs**.
// So the FF5 half was real and the FF6 half was already right at the bank level. A number like that goes
// stale the moment someone re-adds a per-song restriction, which is exactly what this file pins:
//
//   * EVERY song's import bank must carry the game's WHOLE sample library (FF5 40 rows, FF6 71), and the
//     same bytes for every song -- the per-song part is the PROGRAM MAP, not the sample set. A song may hold
//     MORE articulations than the library has rows, because a slot whose tuning differs from the first slot
//     holding the same sample gets a TUNING COPY; a copy shares the sample's bytes, so the invariant is
//     "the library's bytes, and at least the library's row count".
//   * The bank's loops must not click. A loop is played as [loopStart..N) and wrapped back, so the waveform
//     must be at the same point of its cycle at both ends; the measured quantity is the wrap STEP against the
//     waveform's own median step. Before the fix that ratio was >= 4 on 10 of 28 FF5 looped articulations and
//     21 of 44 FF6 ones, against 2 of 25 and 3 of 43 on the CARTRIDGE's own BRR -- a transcode that
//     manufactured about seven times as many clicking loops as the source material contains. The gate is
//     therefore RELATIVE to the cartridge, not an absolute threshold: the bank may add at most four clicking
//     loops over what the source already has, and the source's own count is asserted too so a broken source
//     reading cannot make the comparison vacuous.
//
// WHAT IT WOULD DO IF THE FIX WERE REVERTED. Measured: FF5 seam-clicks 10 vs a bound of 6 (FAIL), FF5 whole
// library 9-15 articulations vs 40 (FAIL). A green run here can only mean both properties hold.
//
// NEEDS THE ROMS. Without them it exits 3 so CTest reports SKIP, because a skipped check is not a passing one.
#include "akseq/chip/spu_adpcm.h"
#include "akseq/codec/snes/ff5_rom_songs_generated.h"
#include "akseq/codec/snes/ff5_sample_library_generated.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ff6_sample_library_generated.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace {

namespace snes = akseq::codec::snes;
namespace spu = akseq::chip::spu;

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL %s\n", what.c_str());
  } else {
    std::printf("  ok   %s\n", what.c_str());
  }
}

// One articulation's byte range in the bank's sample section: the next DISTINCT start, or the end.
struct Range {
  std::size_t begin = 0;
  std::size_t end = 0;
};

std::map<std::size_t, Range> rangesOf(const akseq::play::AkaoBank& bank) {
  std::vector<std::size_t> starts;
  for (const akseq::play::AkaoArticulation& a : bank.articulations) {
    if (a.spuStart >= bank.spuDest) starts.push_back(a.spuStart - bank.spuDest);
  }
  std::sort(starts.begin(), starts.end());
  starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
  std::map<std::size_t, Range> out;
  for (std::size_t i = 0; i < starts.size(); ++i) {
    out[starts[i]] = Range{starts[i], i + 1 < starts.size() ? starts[i + 1] : bank.samples.size()};
  }
  return out;
}

// Decode one articulation's SPU-ADPCM with the hardware's block semantics and measure the wrap step.
// Returns false for a one-shot. `ratioOut` is the wrap step over the loop body's median |sample step|.
bool seamRatio(const akseq::play::AkaoBank& bank, std::size_t articulation, double* ratioOut,
               std::size_t* loopSamplesOut) {
  const akseq::play::AkaoArticulation& art = bank.articulations[articulation];
  if (art.spuStart < bank.spuDest) return false;
  const std::size_t begin = art.spuStart - bank.spuDest;
  const std::map<std::size_t, Range> ranges = rangesOf(bank);
  const auto it = ranges.find(begin);
  if (it == ranges.end()) return false;
  const std::size_t end = std::min<std::size_t>(it->second.end, bank.samples.size());
  if (end <= begin || (end - begin) % 16 != 0) return false;

  std::vector<std::int16_t> pcm;
  spu::History history{};
  std::size_t loopStartBlock = 0;
  bool sawStart = false;
  bool looped = false;
  for (std::size_t off = begin; off + 16 <= end; off += 16) {
    spu::Block block{};
    spu::decodeBlock(bank.samples.data() + off, block, history);
    if (block.loopStart) {
      loopStartBlock = (off - begin) / 16;
      sawStart = true;
    }
    looped = block.loopEnd && block.loopRepeat;
    pcm.insert(pcm.end(), block.samples.begin(), block.samples.end());
  }
  if (!looped || pcm.size() < 64) return false;
  const std::size_t loopSample = sawStart ? loopStartBlock * spu::kSamplesPerBlock : 0;
  if (loopSample >= pcm.size()) return false;

  std::vector<double> steps;
  steps.reserve(pcm.size() - loopSample);
  for (std::size_t i = loopSample + 1; i < pcm.size(); ++i) {
    steps.push_back(std::fabs(static_cast<double>(pcm[i]) - static_cast<double>(pcm[i - 1])));
  }
  if (steps.empty()) return false;
  std::sort(steps.begin(), steps.end());
  const double median = steps[steps.size() / 2];
  const double seam =
      std::fabs(static_cast<double>(pcm[loopSample]) - static_cast<double>(pcm[pcm.size() - 1]));
  *ratioOut = median > 0.5 ? seam / median : (seam > 0.5 ? 999.0 : 0.0);
  *loopSamplesOut = pcm.size() - loopSample;
  return true;
}

// How many of a bank's looped articulations wrap with a step >= 4x the waveform's own step.
int clickingArticulations(const akseq::play::AkaoBank& bank, int* loopedOut) {
  int clicks = 0;
  int looped = 0;
  for (std::size_t a = 0; a < bank.articulationCount(); ++a) {
    double ratio = 0.0;
    std::size_t loopSamples = 0;
    if (!seamRatio(bank, a, &ratio, &loopSamples)) continue;
    ++looped;
    if (ratio >= 4.0) ++clicks;
  }
  if (loopedOut != nullptr) *loopedOut = looped;
  return clicks;
}

// The same metric on the CARTRIDGE's own BRR at the library's own loop offset -- the control that makes the
// bank's figure meaningful. A row the library marks a one-shot is not measured on either side.
int clickingSourceRows(const std::vector<std::uint8_t>& rom, const char* driver) {
  int clicks = 0;
  auto one = [&](std::uint32_t romAddress, std::uint32_t lengthBytes, std::uint32_t loopOffset,
                 std::uint8_t hasLoop) {
    if (hasLoop == 0 || romAddress == 0 || lengthBytes == 0) return;
    if (romAddress + lengthBytes > rom.size() || lengthBytes % 9 != 0) return;
    const akseq::play::BrrStream brr = akseq::play::decodeBrr(
        std::span<const std::uint8_t>(rom.data() + romAddress, lengthBytes));
    if (!brr.looped || brr.pcm.size() < 64) return;
    const std::size_t loopSample = (loopOffset / 9u) * 16u;
    if (loopSample >= brr.pcm.size()) return;
    std::vector<double> steps;
    for (std::size_t i = loopSample + 1; i < brr.pcm.size(); ++i) {
      steps.push_back(
          std::fabs(static_cast<double>(brr.pcm[i]) - static_cast<double>(brr.pcm[i - 1])));
    }
    if (steps.empty()) return;
    std::sort(steps.begin(), steps.end());
    const double median = steps[steps.size() / 2];
    const double seam = std::fabs(static_cast<double>(brr.pcm[loopSample]) -
                                  static_cast<double>(brr.pcm[brr.pcm.size() - 1]));
    const double ratio = median > 0.5 ? seam / median : (seam > 0.5 ? 999.0 : 0.0);
    if (ratio >= 4.0) ++clicks;
  };
  if (std::string(driver) == "ff5") {
    for (std::size_t i = 0; i < snes::kFf5LibrarySampleCount; ++i) {
      const snes::Ff5LibrarySample& s = snes::kFf5LibrarySamples[i];
      one(s.romAddress, s.lengthBytes, s.loopOffset, s.hasLoop);
    }
  } else {
    for (std::size_t i = 0; i < snes::kFf6LibrarySampleCount; ++i) {
      const snes::Ff6LibrarySample& s = snes::kFf6LibrarySamples[i];
      one(s.romAddress, s.lengthBytes, s.loopOffset, s.hasLoop);
    }
  }
  return clicks;
}

std::vector<std::uint8_t> readFile(const std::filesystem::path& path, bool* ok) {
  *ok = false;
  std::vector<std::uint8_t> bytes;
  if (!akseq::play::readFileBytes(path.string(), bytes)) return bytes;
  *ok = true;
  return bytes;
}

}  // namespace

int main() {
  const std::filesystem::path ff5Rom = std::filesystem::path(AKSEQ_FF5_DIR) / "Final Fantasy V (Japan).sfc";
  const std::filesystem::path ff6Rom = std::filesystem::path(AKSEQ_FF6_DIR) / "Final Fantasy VI (Japan).sfc";
  const bool haveFf5 = std::filesystem::exists(ff5Rom);
  const bool haveFf6 = std::filesystem::exists(ff6Rom);
  if (!haveFf5 && !haveFf6) {
    std::printf("SKIP: neither ROM fixture is present\n");
    return 3;
  }

  // ---- [1] the whole game library, per song ------------------------------------------------------------
  if (haveFf5) {
    bool ok = false;
    const std::vector<std::uint8_t> rom = readFile(ff5Rom, &ok);
    std::printf("[ff5 library scope] %zu library row(s); %zu ROM song(s)\n",
                snes::kFf5LibrarySampleCount, snes::kFf5RomSongs.size());
    // The whole-cartridge reference: no title, so no per-song restriction can apply.
    std::string wholeDetail;
    const auto whole = akseq::play::akaoSnesBankForImport("ff5", rom, {}, nullptr, &wholeDetail);
    check(whole != nullptr, "the whole-cartridge FF5 bank builds");
    if (whole != nullptr) {
      std::printf("  whole-cartridge bank: %zu articulation(s), %u bytes\n", whole->articulationCount(),
                  whole->sampleSize);
      check(whole->articulationCount() == snes::kFf5LibrarySampleCount + 2 * whole->noiseKeySplits.size(),
            "the whole-cartridge bank carries every library row plus the noise instrument's zone rows "
            "(+2 per key split; " + std::to_string(whole->noiseKeySplits.size()) + " split(s))");
      std::size_t songCount = 0;
      std::size_t smallest = 1u << 30;
      std::size_t largest = 0;
      std::size_t bytesMismatched = 0;
      std::size_t underfilled = 0;
      std::string firstMismatch;
      for (std::size_t i = 0; i < snes::kFf5RomSongs.size(); ++i) {
        const std::string title(snes::kFf5RomSongs[i].title);
        std::string detail;
        const auto bank =
            akseq::play::akaoSnesBankForImport("ff5", rom, {}, title.c_str(), &detail);
        if (bank == nullptr) continue;
        ++songCount;
        smallest = std::min(smallest, bank->articulationCount());
        largest = std::max(largest, bank->articulationCount());
        // TWO ASSERTIONS, NOT ONE, because the design legitimately adds articulations: a song whose slots
        // hold the same sample at two different tunings gets a TUNING COPY appended (`buildFf5BankForImport`
        // appends rather than inserts, so positional name joins stay exact). A copy shares the sample bytes,
        // so the whole library is present when the byte count matches AND the articulation count reaches the
        // library's row count. Asserting exact equality instead would fail on six real songs, which is how
        // this check was corrected -- the first version demanded 40 everywhere and reported "A Presentiment
        // -> 41 articulation(s), 236,336 bytes", i.e. a correct bank failing a wrong assertion.
        if (bank->sampleSize != whole->sampleSize) {
          ++bytesMismatched;
          if (firstMismatch.empty()) {
            firstMismatch = title + " -> " + std::to_string(bank->sampleSize) + " bytes";
          }
        }
        if (bank->articulationCount() < whole->articulationCount()) ++underfilled;
      }
      std::printf("  %zu song(s) built; articulations %zu..%zu (library %zu); %zu byte mismatch(es); %zu "
                  "song(s) missing a library row\n",
                  songCount, smallest, largest, whole->articulationCount(), bytesMismatched, underfilled);
      check(songCount >= 60, "the ROM table lists the songs this check needs");
      check(bytesMismatched == 0,
            "EVERY FF5 song's import bank holds the whole library's bytes" +
                (firstMismatch.empty() ? std::string() : " -- first difference: " + firstMismatch));
      check(underfilled == 0,
            "EVERY FF5 song's import bank reaches the library's articulation count (copies may exceed it)");
    }

    // ---- [2] the loops in that bank, against the cartridge's own ---------------------------------------
    if (whole != nullptr) {
      int looped = 0;
      const int bankClicks = clickingArticulations(*whole, &looped);
      const int sourceClicks = clickingSourceRows(rom, "ff5");
      std::printf("[ff5 loop seam] %d looped articulation(s); wrap >= 4x on %d of them; the cartridge's own "
                  "BRR is %d\n",
                  looped, bankClicks, sourceClicks);
      check(looped >= 20, "the bank has enough looped articulations for this to mean anything");
      check(sourceClicks < 6, "the cartridge's own loops are clean under this metric");
      // RELATIVE, not absolute: the transcode may not MANUFACTURE clicks. Measured after the fix: bank 3,
      // source 2 (and 10 vs 2 before it), so a bound of source + 4 fails a revert without being brittle.
      check(bankClicks <= sourceClicks + 4,
            "the bank adds at most four clicking loops over the cartridge's own (" +
                std::to_string(bankClicks) + " vs " + std::to_string(sourceClicks) + ")");
    }
  }

  if (haveFf6) {
    bool ok = false;
    const std::vector<std::uint8_t> rom = readFile(ff6Rom, &ok);
    std::printf("[ff6 library scope] %zu library row(s); %zu ROM song(s)\n", snes::kFf6LibrarySampleCount,
                snes::kFf6RomSongCount);
    std::string firstDetail;
    const auto first = akseq::play::akaoSnesBankForImport(
        "ff6", rom, {}, std::string(snes::kFf6RomSongs[0].title).c_str(), &firstDetail);
    check(first != nullptr, "an FF6 song's bank builds");
    if (first != nullptr) {
      std::size_t mismatched = 0;
      std::size_t built = 0;
      std::string firstMismatch;
      for (std::size_t i = 0; i < snes::kFf6RomSongCount; ++i) {
        const std::string title(snes::kFf6RomSongs[i].title);
        std::string detail;
        const auto bank =
            akseq::play::akaoSnesBankForImport("ff6", rom, {}, title.c_str(), &detail);
        if (bank == nullptr) continue;
        ++built;
        if (bank->articulationCount() != first->articulationCount() ||
            bank->sampleSize != first->sampleSize) {
          ++mismatched;
          if (firstMismatch.empty()) firstMismatch = title;
        }
      }
      std::printf("  %zu song(s) built; %zu articulation(s), %u bytes each; %zu differ\n", built,
                  first->articulationCount(), first->sampleSize, mismatched);
      // THE MULTI-ZONE NOISE ROWS (docs/172 section 6): library row 5 (the resident noise seed) is
      // the plan's zoned instrument -- the base row plus the mid/low zone rows appended behind the
      // library, sharing ONE appended sample -- so the bank is the library + one split's two rows.
      check(first->articulationCount() == snes::kFf6LibrarySampleCount + 2,
            "an FF6 song's import bank carries every library row plus the noise instrument's two zone "
            "rows");
      check(mismatched == 0, "EVERY FF6 song's import bank is the whole library" +
                                 (firstMismatch.empty() ? std::string()
                                                        : " -- first difference: " + firstMismatch));

      int looped = 0;
      const int bankClicks = clickingArticulations(*first, &looped);
      const int sourceClicks = clickingSourceRows(rom, "ff6");
      std::printf("[ff6 loop seam] %d looped articulation(s); wrap >= 4x on %d of them; the cartridge's own "
                  "BRR is %d\n",
                  looped, bankClicks, sourceClicks);
      check(looped >= 30, "the FF6 bank has enough looped articulations for this to mean anything");
      check(sourceClicks < 6, "the cartridge's own FF6 loops are clean under this metric");
      check(bankClicks <= sourceClicks + 4,
            "the FF6 bank adds at most four clicking loops over the cartridge's own (" +
                std::to_string(bankClicks) + " vs " + std::to_string(sourceClicks) + ")");
    }
  }

  std::printf("snes_library_scope: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
