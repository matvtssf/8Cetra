#include "akseq/codec/snes/lufia_spc.h"
#include "akseq/codec/snes/lufia_to_akao.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::vector<std::uint8_t> readFileBytes(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

bool testSynthetic() {
  using namespace akseq::codec::snes;
  // Build minimal valid 66048-byte SPC with L1 SFC header at $2800
  std::vector<std::uint8_t> spc(0x10200, 0);
  const char magic[] = "SNES-SPC700 Sound File Data v0.30";
  for (std::size_t i = 0; i < sizeof(magic) - 1; ++i) spc[i] = static_cast<std::uint8_t>(magic[i]);
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 0x1E;
  spc[0x25] = 0xC3;
  spc[0x26] = 0x16;
  const std::size_t aram = 0x100;
  spc[aram + 0x2800] = 'S';
  spc[aram + 0x2801] = 'F';
  spc[aram + 0x2802] = 'C';
  spc[aram + 0x2803] = 0x48;
  spc[aram + 0x2804] = 'T';
  spc[aram + 0x2805] = 'E';
  spc[aram + 0x2806] = 'S';
  spc[aram + 0x2807] = 'T';
  for (int i = 0; i < 8; ++i) spc[aram + 0x2810 + i] = 0xFF;
  spc[aram + 0x2810] = 0x00;
  spc[aram + 0x2820] = 0x40;
  spc[aram + 0x2821] = 0x28;
  spc[aram + 0x2840] = 0x28;
  spc[aram + 0x2841] = 0x50;
  spc[aram + 0x2842] = 0xFF;
  // Track 0: $F7 00 00, note C4 dur=24 gate=24 vel=127, $FE
  spc[aram + 0x2850] = 0xF7;
  spc[aram + 0x2851] = 0x00;
  spc[aram + 0x2852] = 0x00;
  spc[aram + 0x2853] = 0x30;
  spc[aram + 0x2854] = 0x18;
  spc[aram + 0x2855] = 0x18;
  spc[aram + 0x2856] = 0x7F;
  spc[aram + 0x2857] = 0xFE;

  const auto dec = decodeLufiaSpc(spc);
  if (!dec.ok()) {
    std::fprintf(stderr, "synthetic L1 decode failed: %s\n", dec.error.detail.c_str());
    return false;
  }
  if (dec.value.version != LufiaVersion::Lufia1 || dec.value.songName != "TEST" ||
      dec.value.sequence.tracks[0].endTick != 24) {
    std::fprintf(stderr, "synthetic L1 metadata/ticks mismatch\n");
    return false;
  }
  LufiaTargetOptions opt;
  opt.version = LufiaVersion::Lufia1;
  opt.headTempoPeriod = lufiaTempoPeriodFor(0x48);
  const auto bridged = lufiaToAkao(dec.value.sequence, opt);
  if (bridged.sequence.driver != akseq::codec::akao::SourceDriver::Akao ||
      bridged.sequence.tracks[0].endTick != 24) {
    std::fprintf(stderr, "synthetic L1 bridge failed\n");
    return false;
  }

  // Non-Lufia ARAM must be rejected
  std::vector<std::uint8_t> bad(0x10200, 0);
  const auto badDec = decodeLufiaSpc(bad);
  if (badDec.ok()) {
    std::fprintf(stderr, "bad SPC should have failed\n");
    return false;
  }
  return true;
}

}  // namespace

int main() {
  if (!testSynthetic()) return 1;

  const fs::path l1Dir(AKSEQ_LUFIA1_DIR);
  const fs::path l2Dir(AKSEQ_LUFIA2_DIR);
  if (!fs::exists(l1Dir) || !fs::exists(l2Dir)) {
    std::printf("SKIP: Lufia1SNES/ or Lufia2SNES/ fixtures absent\n");
    return 3;
  }

  int l1Count = 0;
  int l2Count = 0;
  bool verifiedPlayback = false;

  for (const auto& entry : fs::directory_iterator(l1Dir)) {
    if (entry.path().extension() != ".spc") continue;
    const auto bytes = readFileBytes(entry.path());
    const auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
    if (!dec.ok() || dec.value.version != akseq::codec::snes::LufiaVersion::Lufia1) {
      std::fprintf(stderr, "L1 decode failed on %s: %s\n", entry.path().string().c_str(),
                   dec.error.detail.c_str());
      return 1;
    }
    akseq::play::LufiaBankMaps maps;
    std::string detail;
    const auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps, &detail);
    if (!bank || bank->articulations.empty()) {
      std::fprintf(stderr, "L1 bank failed on %s: %s\n", entry.path().string().c_str(),
                   detail.c_str());
      return 1;
    }
    akseq::codec::snes::LufiaTargetOptions opt;
    opt.version = dec.value.version;
    opt.programMap = &maps.programMap;
    opt.loopStartTick = dec.value.loopStartTick;
    opt.loopEndTick = dec.value.loopEndTick;
    opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
    const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
    if (bridged.sequence.tracks.size() != 8) return 1;
    if (!verifiedPlayback) {
      akseq::play::PlayerOptions pOpts;
      pOpts.bank = bank;
      akseq::play::Player player(bridged.sequence, pOpts);
      std::vector<std::int16_t> pcm(44100 * 2, 0);
      player.render(pcm.data(), 44100);
      double energy = 0.0;
      for (std::int16_t s : pcm) energy += static_cast<double>(s) * s;
      if (energy <= 0.0) {
        std::fprintf(stderr, "L1 playback produced silence on %s\n", entry.path().string().c_str());
        return 1;
      }
      verifiedPlayback = true;
    }
    ++l1Count;
  }

  for (const auto& entry : fs::directory_iterator(l2Dir)) {
    if (entry.path().extension() != ".spc") continue;
    const auto bytes = readFileBytes(entry.path());
    const auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
    if (!dec.ok() || dec.value.version != akseq::codec::snes::LufiaVersion::Lufia2) {
      std::fprintf(stderr, "L2 decode failed on %s: %s\n", entry.path().string().c_str(),
                   dec.error.detail.c_str());
      return 1;
    }
    akseq::play::LufiaBankMaps maps;
    std::string detail;
    const auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps, &detail);
    if (!bank || bank->articulations.empty()) {
      std::fprintf(stderr, "L2 bank failed on %s: %s\n", entry.path().string().c_str(),
                   detail.c_str());
      return 1;
    }
    akseq::codec::snes::LufiaTargetOptions opt;
    opt.version = dec.value.version;
    opt.programMap = &maps.programMap;
    opt.loopStartTick = dec.value.loopStartTick;
    opt.loopEndTick = dec.value.loopEndTick;
    opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
    const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
    if (bridged.sequence.tracks.size() != 8) return 1;
    ++l2Count;
  }

  if (l1Count != 35 || l2Count != 63) {
    std::fprintf(stderr, "Expected 35 L1 + 63 L2 SPCs, got %d + %d\n", l1Count, l2Count);
    return 1;
  }
  std::printf("PASS: lufia_spc (synthetic + %d L1 + %d L2 SPCs + bank + bridge + audio)\n",
              l1Count, l2Count);
  return 0;
}
