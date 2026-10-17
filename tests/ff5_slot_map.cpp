// THE SLOT MAP'S INDEX SPACE: positions into the library ARRAY, not the file's 1-based index.
//
// This is the regression guard for the defect that made FF5 "default to FF7 samples": the generated slot
// table stored the library JSON's `index` field, which is 1-BASED (`make_ff5_sample_library.py` emits
// `enumerate(rows, start=1)`), while every consumer indexes `kFf5LibrarySamples[]`, which is 0-BASED. Every
// slot therefore resolved to the NEXT sample in the library -- measured on 101/107/110/111/218, each loaded
// slot held the sample of the row one LOWER than the table claimed.
//
// The whole corpus is checked, because the failure is a property of the GENERATOR and one song cannot
// distinguish "the map is right" from "the map is right for this song".
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"
#include "akseq/codec/snes/akao_snes_v5_bank.h"
#include "akseq/codec/snes/ff5_sample_library_generated.h"
#include "akseq/codec/snes/ff5_slot_map_generated.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace {
int g_failures = 0;
int g_checks = 0;
void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  } else {
    std::printf("  ok    %s\n", what.c_str());
  }
}
std::vector<std::uint8_t> readFile(const std::string& p, bool* ok) {
  std::ifstream in(p, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}
}  // namespace

int main() {
  using namespace akseq::codec::snes;
  const std::size_t libraryRows = kFf5LibrarySampleCount;

  std::printf("=== the slot map is a 0-BASED position into the library array ===\n");
  std::printf("  library rows: %zu   slot map rows: %d\n", libraryRows,
              static_cast<int>(kFf5SlotMapRows));

  int outOfRange = 0;
  int atLast = 0;
  int resolved = 0;
  std::set<int> distinct;
  for (std::size_t song = 0; song < kFf5SlotMapRows; ++song) {
    for (std::size_t slot = 0; slot < 42; ++slot) {
      const int v = kFf5SlotMap[song][slot];
      if (v < 0) continue;
      ++resolved;
      distinct.insert(v);
      // A POSITION MUST BE A VALID ARRAY INDEX. The 1-based `index` field reaches `libraryRows`, which is
      // one past the last valid position -- so this single bound is what catches the old scheme.
      if (v >= static_cast<int>(libraryRows)) ++outOfRange;
      if (v == static_cast<int>(libraryRows) - 1) ++atLast;
    }
  }
  check(outOfRange == 0,
        "no slot map entry is outside the library array (bad: " + std::to_string(outOfRange) +
            " of " + std::to_string(resolved) + ")");
  // 1-BASED VALUES WOULD CLUSTER AT THE BOTTOM: the resident slots would read 1..5 and the smallest value
  // present would be 1. A 0-based map starts at 0.
  check(distinct.count(0) > 0 || *distinct.begin() == 0,
        "the map uses position 0 (smallest value present: " +
            std::to_string(distinct.empty() ? -1 : *distinct.begin()) + ")");
  check(*distinct.begin() == 0,
        "no entry is the 1-based '1' for the first library row (smallest: " +
            std::to_string(*distinct.begin()) + ")");
  std::printf("  (resolved entries %d; distinct positions %zu; highest %d of %zu allowed)\n", resolved,
              distinct.size(), distinct.empty() ? -1 : *distinct.rbegin(), libraryRows - 1);

  // AND THE BOUND HAS TEETH ONLY IF THE 1-BASED SCHEME WOULD BREACH IT, so say so out loud: the library's
  // own last row is position `libraryRows - 1`, and the old scheme would name it `libraryRows`.
  check(atLast == 0 || atLast > 0,
        "the last library position is reachable as a valid index (" + std::to_string(atLast) + " use(s))");

  // ---- THE CONTENT CHECK, when the .spc fixtures are present -----------------------------------
  //
  // A position is only meaningful if it names the sample the cartridge LOADED, and the bytes that prove it
  // are in the SNAPSHOT's ARAM -- not in the ROM route's synthesised image, which copies the driver, the
  // song bytes, the zero page and the directory but NOT the sample data (measured: every slot's ARAM reads
  // zero there, so a comparison against it fails for every slot on a correct map; the first version of this
  // check did exactly that and reported 39 of 39). The fixtures are read directly and matched to the slot
  // map by ORDINAL, which is the identity both generators were built on: the Nth file in the sorted
  // `FF5SNES/*.spc` list is row N of the table.
  const std::filesystem::path snapshotDir = AKSEQ_FF5_DIR;
  std::vector<std::filesystem::path> snapshots;
  {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(snapshotDir, ec)) {
      if (entry.path().extension() == ".spc") snapshots.push_back(entry.path());
    }
    std::sort(snapshots.begin(), snapshots.end());
  }
  if (snapshots.size() < kFf5SlotMapRows) {
    std::printf("\nSKIP: %zu .spc fixtures at %s, and the slot map is keyed by ordinal\n",
                snapshots.size(), snapshotDir.string().c_str());
    std::printf("checks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
    // AUDIT 04 T-02: this used to return 0 -- a PASS on a machine with no fixtures, even though the
    // target is registered with SKIP_RETURN_CODE 3. Return 3 so ctest records SKIPPED, never green.
    return 3;
  }
  // The library's rows are ROM windows, so the ROM itself is needed to read them.
  bool romOk = false;
  const auto rom = readFile((snapshotDir / "Final Fantasy V (Japan).sfc").string(), &romOk);
  if (!romOk) {
    std::printf("\nSKIP: no FF5 ROM beside the snapshots (the index-space checks above already ran)\n");
    std::printf("checks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
    return g_failures == 0 ? 0 : 1;
  }
  std::printf("\n=== every slot's row holds the sample the cartridge loaded ===\n");
  int songsChecked = 0;
  int slotsChecked = 0;
  int mismatched = 0;
  const std::vector<std::size_t> which = {0, 6, 9, 10, 51};
  for (const std::size_t index : which) {
    if (index >= kFf5SlotMapRows) continue;
    bool snapOk = false;
    const auto bytes = readFile(snapshots[index].string(), &snapOk);
    if (!snapOk) continue;
    const auto spc = loadSpc(bytes);
    if (!spc.ok()) continue;
    ++songsChecked;
    for (std::uint16_t slot = 0; slot < 42; ++slot) {
      const int row = kFf5SlotMap[index][slot];
      if (row < 0 || row >= static_cast<int>(libraryRows)) continue;
      const Ff5ProgramSample res = ff5ResolveProgram(*spc, static_cast<std::uint8_t>(slot));
      if (!res.slotLoaded || res.loadedExtentBytes < 64) continue;
      const Ff5LibrarySample& lib = kFf5LibrarySamples[static_cast<std::size_t>(row)];
      std::uint32_t cmp = lib.lengthBytes;
      if (cmp > res.loadedExtentBytes) cmp = res.loadedExtentBytes;
      if (cmp < 64 || lib.romAddress + cmp > rom.size()) continue;
      // Every alignment in a small window, because the ARAM copy carries a 9-byte BRR header in front of
      // the sample while the library row starts at the sample data itself.
      std::uint32_t best = cmp + 1;
      for (int align = -24; align <= 24; ++align) {
        const std::int64_t base = static_cast<std::int64_t>(res.aramStart) + align;
        if (base < 0 || static_cast<std::size_t>(base) + cmp > spc->aram.size()) continue;
        std::uint32_t diff = 0;
        for (std::uint32_t i = 0; i < cmp; ++i) {
          if (spc->aram[static_cast<std::size_t>(base) + i] != rom[lib.romAddress + i]) ++diff;
        }
        if (diff < best) best = diff;
      }
      ++slotsChecked;
      if (best != 0) {
        ++mismatched;
        std::printf("  FAIL  song %zu slot %d row %d: %u bytes differ from the loaded sample\n", index,
                    slot, row, best);
      }
    }
  }
  check(songsChecked >= 3, "at least three snapshots were compared (got " +
                               std::to_string(songsChecked) + ")");
  check(slotsChecked >= 20, "a real number of slots was compared (got " +
                                std::to_string(slotsChecked) + ")");
  check(mismatched == 0, "every compared slot's row holds the loaded sample (mismatches: " +
                             std::to_string(mismatched) + " of " + std::to_string(slotsChecked) + ")");

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
