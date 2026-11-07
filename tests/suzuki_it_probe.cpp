// Akao Sequencer — the Suzuki→IT sample-census probe (the user's "only one sample outputting").
//
// Fixture-gated on SMRPGSNES/ (clean SKIP, exit 3). Exports the SAME song to IT twice —
// once from the BRIDGED model (what exportSequence() prefers while a playback sequence
// exists) and once from the LANDED model (the fallback when it does not) — and reports the
// sample count each path bakes. The landed model carries $DE ProgChange events and no 0xA1,
// so the writer's used-articulation pre-pass resolves every note to program 0.

#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/codec/snes/suzuki_to_akao.h"
#include "akseq/play/akao_bank.h"
#include "akseq/codec/it/it_write.h"

namespace it = akseq::codec::it;

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> readFile(const std::filesystem::path& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

int probe(const std::string& spcPath, const char* label) {
  namespace snes = akseq::codec::snes;
  namespace play = akseq::play;
  bool ok = false;
  const auto spc = readFile(spcPath, &ok);
  if (!ok) {
    std::printf("  unreadable: %s\n", spcPath.c_str());
    return 1;
  }
  auto decoded = snes::decodeSuzukiSpc(spc, snes::SuzukiDecodeOptions{});
  if (!decoded.ok()) {
    std::printf("  decode failed: %s\n", decoded.error.detail.c_str());
    return 1;
  }
  play::SuzukiBankMaps maps;
  std::string detail;
  auto bank = play::buildSuzukiSpcBankForImport(spc, decoded.value, &maps, &detail);
  if (bank == nullptr) {
    std::printf("  bank failed: %s\n", detail.c_str());
    return 1;
  }
  snes::SuzukiTargetOptions bridge;
  bridge.programMap = &maps.programMap;
  bridge.kitRow = &maps.kitRow;
  bridge.kitKey = &maps.kitKey;
  bridge.kitVolume = &maps.kitVolume;
  bridge.kitPan = &maps.kitPan;
  bridge.programVolume = &maps.programVolume;
  bridge.headTempoPeriod = snes::suzukiTempoPeriodFor(0x81);
  const auto bridged = snes::suzukiToAkao(decoded.value.sequence, bridge);

  const akseq::codec::akao::Sequence* const seqs[] = {&bridged.sequence,
                                                      &decoded.value.sequence};
  for (const akseq::codec::akao::Sequence* seq : seqs) {
    it::ExportReport report;
    it::WriteOptions options;
    auto exported = it::exportItFile(*seq, *bank, nullptr, nullptr, options, &report);
    if (exported.ok()) {
      std::printf("  %s %s: bytes=%zu samples=%d diagnostics=%zu\n", label,
                  seq == &bridged.sequence ? "BRIDGED" : "LANDED ", exported.value.size(),
                  report.sampleCount, report.diagnostics.size());
    } else {
      std::printf("  %s %s: export failed: %s\n", label,
                  seq == &bridged.sequence ? "BRIDGED" : "LANDED ",
                  exported.error.detail.c_str());
    }
  }
  return 0;
}

}  // namespace

#ifndef AKSEQ_SMRPG_DIR
#define AKSEQ_SMRPG_DIR "SMRPGSNES"
#endif

int main() {
  namespace fs = std::filesystem;
  const fs::path dir{AKSEQ_SMRPG_DIR};
  if (!fs::is_directory(dir)) {
    std::printf("SKIP: SMRPGSNES/ is absent\n");
    return 3;
  }
  int rc = 0;
  rc += probe((dir / "101 Happy Adventure, Delightful Adventure.spc").string(), "smrpg101");
  rc += probe((dir / "106 The Sword Descends and the Stars Scatter.spc").string(), "smrpg106");
  return rc == 0 ? 0 : 1;
}
