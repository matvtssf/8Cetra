// scratch/lead/ff5_tuning_dump.cpp -- the FF5 bank's ACTUAL unity key per articulation, next to the
// cartridge's own DSP pitch for the same sample.
//
// WHY IT EXISTS. An inference chain was about to be built on `akseq_bank`, which reports the file's
// collections and is ambiguous about which one a row belongs to. This asks the FF5 builder directly, for one
// named snapshot, so the number compared with the cartridge is the number the player uses.
//
// USAGE: ff5_tuning_dump [songIndex]
// BUILD (after `. tools/devshell.ps1`):
//   cl /nologo /std:c++20 /EHsc /MD /O2 /I core\include scratch\lead\ff5_tuning_dump.cpp ^
//      /Fe:scratch\lead\ff5_tuning_dump.exe /link build-ui\core\akseq_core.lib ^
//      build-ui\_deps\zlib-build\zlibstatic.lib build-ui\core\src\chip\akseq_chip.lib
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"
#include "akseq/codec/snes/akao_snes_v5_bank.h"
#include "akseq/play/akao_bank.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>

namespace {

std::vector<std::uint8_t> readFile(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
  namespace snes = akseq::codec::snes;
  namespace play = akseq::play;

  const std::vector<std::uint8_t> rom = readFile("FF5SNES/Final Fantasy V (Japan).sfc");
  if (rom.empty() || !snes::probeFf5Rom(rom).isFf5Rom) {
    std::printf("SKIP: no FF5 ROM fixture\n");
    return 3;
  }
  const std::size_t index = argc > 1 ? static_cast<std::size_t>(std::atoi(argv[1])) : 6;
  if (index >= snes::kFf5RomSongs.size()) return 2;
  const auto spc = snes::buildFf5SpcFromRom(rom, snes::kFf5RomSongs[index]);
  if (!spc.ok()) return 3;
  auto parsed = snes::loadSpc(spc.value);
  if (!parsed.ok()) {
    std::printf("FAIL: the synthesised snapshot did not parse\n");
    return 1;
  }

  const snes::Ff5Probe probe = snes::probeFf5Spc(parsed.value);
  const std::vector<snes::Ff5InstrumentSlot> slots = snes::ff5InstrumentSlots(parsed.value);
  std::printf("song %zu \"%s\": %zu slot(s)\n", index, std::string(snes::kFf5RomSongs[index].title).c_str(),
              slots.size());
  std::printf("%-5s %-6s %-8s %-9s %-9s\n", "slot", "tuning", "sentinel", "semitones", "unityKey");
  for (std::size_t s = 0; s < slots.size(); ++s) {
    int unity = 72;
    int fine = 0;
    // The same law the bank uses, so this table cannot disagree with it.
    const std::uint16_t w = slots[s].tuning;
    const double t1 = static_cast<double>(w & 0xFFu);
    const double t2 = static_cast<double>((w >> 8) & 0xFFu);
    double scale = t1 <= 0x7F ? 1.0 + t1 / 256.0 : t1 / 256.0;
    scale += t2 / 65536.0;
    const double semitones = scale > 0.0 ? std::log2(scale) * 12.0 : 0.0;
    (void)unity;
    (void)fine;
    std::printf("%-5zu $%04X  %-8s %+9.3f  %+d\n", s, w, slots[s].tuningIsSentinel ? "yes" : "no", semitones,
                scale > 0.0 ? static_cast<int>(std::lround(69.0 - semitones)) : 72);
  }

  const auto bank = play::buildFf5BankForImport(rom, spc.value, nullptr, std::string(snes::kFf5RomSongs[index].title).c_str());
  if (!bank) {
    std::printf("FAIL: the FF5 bank builder returned nothing\n");
    return 1;
  }
  std::printf("\nFF5 bank: %zu articulation(s)\n", bank->articulations.size());
  std::printf("%-5s %-10s %-11s %-9s\n", "art", "unityKey", "fineCents", "pitch(56)");
  for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
    const auto& a = bank->articulations[i];
    const double p = 4096.0 * std::pow(2.0, (56 - a.unityKey) + a.fineTuneCents / 100.0) / std::pow(2.0, 0.0);
    std::printf("%-5zu %-10d %-11d $%04X\n", i, a.unityKey, a.fineTuneCents,
                static_cast<unsigned>(std::lround(p)));
  }
  return 0;
}
