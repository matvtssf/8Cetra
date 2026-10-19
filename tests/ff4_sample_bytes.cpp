// Akao Sequencer -- the imported-SNES ARAM figure must quote the song's ORIGINAL BRR bytes, not the encoded
// PSX-ADPCM copies this build plays.
//
// THE USER, 2026-10-19: "when I import from FF4, the samples used somehow extends past the 64k limit which is
// odd. The sample list only has 22 samples. ... if the samples aren't modified they shouldn't even be CHANGING
// the samples ... we shouldn't have to decode BRR and re-encode to BRR."
//
// The SPC writers already copy the base snapshot's sample bank byte-for-byte (gated by `ff4_free_space`); the
// 96 KiB-versus-64 KiB reading came from the ARAM METER, which counted the playback bank's 44.1 kHz PSX-ADPCM
// copies of the whole 22-sample library. `AkaoArticulation::sourceBrrBytes` now records what the source image
// held, and the meter quotes that. This test asserts the FF4 builder populates it from the cartridge records and
// that the samples the Final Battle actually uses fit inside the S-DSP's 64 KiB sample memory.
//
// Fixture-gated: exits 3 (CTest SKIP) when FF4SNES/ is absent.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "akseq/play/akao_bank.h"

#ifndef AKSEQ_FF4_DIR
#error "AKSEQ_FF4_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace {

bool readFile(const std::string& path, std::vector<std::uint8_t>* out) {
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) return false;
  std::fseek(file, 0, SEEK_END);
  const long size = std::ftell(file);
  if (size <= 0) {
    std::fclose(file);
    return false;
  }
  std::fseek(file, 0, SEEK_SET);
  out->assign(static_cast<std::size_t>(size), 0);
  const bool ok = std::fread(out->data(), 1, out->size(), file) == out->size();
  std::fclose(file);
  return ok;
}

}  // namespace

int main() {
  using namespace akseq;
  const std::string romPath = std::string(AKSEQ_FF4_DIR) + "/Final Fantasy IV (Japan).sfc";
  std::vector<std::uint8_t> rom;
  if (!readFile(romPath, &rom)) {
    std::printf("SKIP: %s is not present\n", romPath.c_str());
    return 3;
  }
  std::string detail;
  std::shared_ptr<const play::AkaoBank> bank = play::buildFf4BankForImport(rom, {}, &detail);
  if (bank == nullptr) {
    std::printf("FAIL: the FF4 bank builder refused the cartridge: %s\n", detail.c_str());
    return 1;
  }
  int failures = 0;
  int withSourceBytes = 0;
  std::uint64_t sourceTotal = 0;
  std::uint64_t encodedTotal = 0;
  for (std::size_t art = 0; art < bank->articulationCount(); ++art) {
    const play::AkaoArticulation& articulation = bank->articulations[art];
    if (articulation.sourceBrrBytes > 0) ++withSourceBytes;
    sourceTotal += articulation.sourceBrrBytes;
  }
  encodedTotal = bank->sampleSize;
  if (withSourceBytes != static_cast<int>(bank->articulationCount())) {
    std::printf("FAIL: only %d of %zu articulations carry a source BRR byte count\n", withSourceBytes,
                bank->articulationCount());
    ++failures;
  }
  if (sourceTotal == 0 || sourceTotal >= encodedTotal) {
    std::printf("FAIL: source BRR total %llu is not below the encoded total %llu (expected: BRR is smaller)\n",
                static_cast<unsigned long long>(sourceTotal), static_cast<unsigned long long>(encodedTotal));
    ++failures;
  }

  // THE SEVEN SAMPLES "THE FINAL BATTLE" USES, by the names the import report printed on 2026-10-19:
  // program 0x40+k selects slots whose sample ids are 6, 1, 9, 16, 5, 14, 15 (1-based). The bank builds one
  // articulation per cartridge record in id order, so the articulation index is id - 1.
  const int usedIds[] = {6, 1, 9, 16, 5, 14, 15};
  std::uint64_t usedTotal = 0;
  for (const int id : usedIds) {
    if (id < 1 || static_cast<std::size_t>(id) > bank->articulationCount()) {
      std::printf("FAIL: used sample id %d is outside the bank\n", id);
      ++failures;
      continue;
    }
    usedTotal += bank->articulations[static_cast<std::size_t>(id - 1)].sourceBrrBytes;
  }
  constexpr std::uint64_t kSdspSampleLimit = 64ull * 1024ull;
  if (usedTotal == 0 || usedTotal >= kSdspSampleLimit) {
    std::printf("FAIL: the Final Battle's used BRR bytes %llu do not fit the 64 KiB sample memory\n",
                static_cast<unsigned long long>(usedTotal));
    ++failures;
  }

  if (failures != 0) {
    std::printf("ff4 sample bytes: %d check(s) FAILED\n", failures);
    return 1;
  }
  std::printf("ff4 sample bytes: PASS - %zu articulation(s) carry source BRR sizes; whole library %llu BRR "
              "bytes (encoded %llu); The Final Battle's 7 used samples %llu BRR bytes, under the %llu-byte "
              "S-DSP limit\n",
              bank->articulationCount(), static_cast<unsigned long long>(sourceTotal),
              static_cast<unsigned long long>(encodedTotal), static_cast<unsigned long long>(usedTotal),
              static_cast<unsigned long long>(kSdspSampleLimit));
  return 0;
}
