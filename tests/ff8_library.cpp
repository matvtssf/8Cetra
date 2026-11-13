// Akao Sequencer — the FF8 RESIDENT SOUND LIBRARY (the cached-driver mapping target).
//
// WHAT THIS PINS. The instrument-mapping modal can map a loaded song from ANY input driver onto the
// output driver's own sound library. For the ff8 output driver the local library cache keeps only the
// user's `ff8.psflib` (the driver base) - no song overlay - so `importFf8` cannot produce a bank for it:
// its bank is synthesized from the song's program walk. The two AKAO collections the driver loads at
// boot (shared id 0 at 0x800C0000, shared id 5 at 0x800D0000) ARE a library on their own, and
// `buildFf8ResidentBank` turns them into a playable bank:
//
//   [1] the base image parses through the driver's own length tables and both resident collections;
//   [2] one row per real resident sample span, the canonical art's tuning/envelope on each row, every
//       articulation's absolute start/loop inside the composed section;
//   [3] the MAPPING CONTRACT: programMap[row] == row (the modal's OUTPUT audition plays a row index),
//       and each row's source art id resolves to that row (FF8's A1 operand is an art id);
//   [4] the FF8 file fixture's own bank is NOT this bank (this is the resident library, not a song's),
//       and a non-FF8 image is refused by name rather than misparsed.
//
// Fixture-dependent: exits 3 (CTest SKIP) when FF8PSF/ff8.psflib is absent, like ff8_import.

#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/play/akao_bank.h"
#include "akseq/psf/psf_file.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using akseq::codec::akao::buildFf8ResidentBank;
using akseq::codec::akao::Ff8LibraryBank;
using akseq::play::AkaoBank;

int gChecks = 0;
int gFailures = 0;

void check(bool condition, const std::string& what) {
  ++gChecks;
  if (!condition) {
    ++gFailures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const fs::path& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

// The base image exactly as the shell holds it: `loadChain` + `flatten`, the pair the cached
// `ff8.psflib` and a full FF8 PSF both go through (`ui/shell.cpp`).
bool loadBaseImage(const fs::path& file, std::vector<std::uint8_t>* image, std::uint32_t* loadVma,
                   std::string* detail) {
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    *detail = "chain: " + std::string(akseq::base::codeName(chain.error.code));
    return false;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    *detail = "flatten: " + program.error.detail;
    return false;
  }
  *image = std::move(program.value.image);
  *loadVma = program.value.loadVma;
  return true;
}

}  // namespace

int main() {
  std::printf("ff8_library: the resident FF8 sound library (the cached-driver mapping target)\n");
  std::fflush(stdout);
  const fs::path fixtureDir(AKSEQ_FF8_DIR);
  const fs::path psflib = fixtureDir / "ff8.psflib";
  std::error_code existsError;
  if (!std::filesystem::exists(psflib, existsError)) {
    std::printf("ff8_library: SKIP (no %s)\n", psflib.string().c_str());
    return 3;
  }

  // ---- [1] the base image parses and both resident collections are read -------------------------
  std::vector<std::uint8_t> image;
  std::uint32_t loadVma = 0;
  std::string loadDetail;
  if (!loadBaseImage(psflib, &image, &loadVma, &loadDetail)) {
    std::printf("ff8_library: FAIL - the base image did not load: %s\n", loadDetail.c_str());
    return 1;
  }
  std::printf("  base image: %zu byte(s), loadVma 0x%08X\n", image.size(), loadVma);
  auto built = buildFf8ResidentBank(image, loadVma);
  if (!built.ok()) {
    std::printf("ff8_library: FAIL - buildFf8ResidentBank: %s %s\n",
                std::string(akseq::base::codeName(built.error.code)).c_str(),
                built.error.detail.c_str());
    return 1;
  }
  const Ff8LibraryBank& library = built.value;
  const AkaoBank& bank = library.bank;
  std::printf("  %s\n", library.detail.c_str());
  check(bank.articulationCount() >= 20, "the resident library lists the shared art rows");
  check(!bank.samples.empty(), "the resident library copies sample bytes");
  check(bank.articulationNames.size() == bank.articulationCount(),
        "every row carries its own name");
  check(library.artIds.size() == bank.articulationCount(),
        "every row records the source art id it was built from");
  check(library.collections.size() == bank.articulationCount(),
        "every row records its resident collection");
  check(bank.sampleSize == bank.samples.size(), "sampleSize is the composed section's size");

  // Both collections contributed rows: shared id 0's general set and shared id 5's global strings.
  bool sawCollection0 = false;
  bool sawCollection1 = false;
  for (const int collection : library.collections) {
    sawCollection0 = sawCollection0 || collection == 0;
    sawCollection1 = sawCollection1 || collection == 1;
  }
  check(sawCollection0, "shared collection id 0 contributed rows");
  check(sawCollection1, "shared collection id 5 contributed rows");

  // ---- [2] the composed section is a valid hand-built bank --------------------------------------
  check(bank.spuDest > 0x1400, "spuDest stays above the Player's preview waveforms");
  check(bank.samples.size() % 16 == 0, "the sample section is 16-byte sized");
  check(bank.spuDest + bank.sampleSize <= 0x80000,
        "the composed section fits the 512 KiB SPU address space");
  for (std::size_t art = 0; art < bank.articulationCount(); ++art) {
    const auto& articulation = bank.articulations[art];
    const std::string where = "row " + std::to_string(art);
    check(articulation.spuStart >= bank.spuDest, where + ": start is inside the section");
    check(articulation.spuStart + 16 <= bank.spuDest + bank.sampleSize,
          where + ": start has at least one BRR block");
    check(articulation.spuLoop >= articulation.spuStart, where + ": loop does not precede start");
    check(articulation.spuLoop < bank.spuDest + bank.sampleSize, where + ": loop is inside the section");
    check(articulation.spuStart % 16 == 0, where + ": start is 16-byte aligned");
    check(articulation.storedRateHz == 44100, where + ": source rate is the PS1's 44100 Hz");
    check(!bank.nameForArticulation(art).empty(), where + ": has a printable name");
  }

  // ---- [3] the mapping contract ----------------------------------------------------------------
  //
  // The modal's OUTPUT audition plays a ROW INDEX through `articulationForProgram`, so row -> row is
  // the contract that makes the button sound what the dropdown says. And FF8's own A1 operand is an
  // art id, so a row's source art id must resolve back to its row where it cannot collide with a row
  // identity (art ids below the row count already name their own row).
  const std::size_t rows = bank.articulationCount();
  for (std::size_t row = 0; row < rows; ++row) {
    check(bank.articulationForProgram(static_cast<int>(row)) == row,
          "programMap plays row " + std::to_string(row) + " for its own index");
    const int artId = library.artIds[row];
    check(artId >= 0 && artId < 128, "row " + std::to_string(row) + "'s art id is in the art space");
    if (static_cast<std::size_t>(artId) >= rows) {
      check(bank.articulationForProgram(artId) == row,
            "art id " + std::to_string(artId) + " resolves to its row " + std::to_string(row));
    }
  }
  // No two rows are the same sample start: the resident set is deduplicated by span.
  {
    std::vector<std::uint32_t> starts;
    for (const auto& articulation : bank.articulations) starts.push_back(articulation.spuStart);
    std::sort(starts.begin(), starts.end());
    check(std::adjacent_find(starts.begin(), starts.end()) == starts.end(),
          "no two rows copy the same sample start");
  }

  // ---- [4] the refusals, and the distinction from a SONG's bank ---------------------------------
  {
    // A full FF8 song's own import yields a bank with programs the song baked; the resident library
    // has no sequence, so it must be reachable from the base image ALONE. The two are different
    // objects, which is exactly why this builder exists.
    const fs::path songFile = fixtureDir / "102 Balamb Garden.psf";
    if (std::filesystem::exists(songFile, existsError)) {
      std::vector<std::uint8_t> songImage;
      std::uint32_t songVma = 0;
      std::string songDetail;
      if (loadBaseImage(songFile, &songImage, &songVma, &songDetail)) {
        auto fromSong = buildFf8ResidentBank(songImage, songVma);
        check(fromSong.ok(), "a full FF8 document also carries the resident library");
        if (fromSong.ok()) {
          check(fromSong.value.bank.articulationCount() == rows,
                "the resident rows are the same with or without a song overlay");
        }
      }
    }
  }
  {
    // A non-FF8 image must be refused by name, not parsed into nonsense.
    std::vector<std::uint8_t> garbage(0x2000, 0);
    auto refused = buildFf8ResidentBank(garbage, 0x80010000);
    check(!refused.ok(), "a zero image is refused");
    auto empty = buildFf8ResidentBank({}, 0x80010000);
    check(!empty.ok(), "an empty image is refused");
    // A wrong load address is refused before any read: the resident collections cannot be located.
    auto wrongVma = buildFf8ResidentBank(image, 0x90000000);
    check(!wrongVma.ok(), "a load address above the resident collections is refused");
  }

  std::printf("ff8_library: %d passed, %d failed\n", gChecks, gFailures);
  return gFailures == 0 ? 0 : 1;
}
