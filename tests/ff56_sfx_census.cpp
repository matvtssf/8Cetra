// FF5/FF6/CT sound-effect census: decode every resident effect through each game's own decoder and
// count the notes the OLD constant 0x3FFF wrap threshold moved — i.e. notes that used to bottom out
// and now play the pitch the cartridge plays (the game-generic AkaoBank::pitchFor step ceiling).
// Also prints each effect's shape facts (events/notes/lastTick/period) for the driver-difference work.
// Scratch tool for the 2026-10-28 SPC-driver round; no WAVs are written.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace {
std::vector<std::uint8_t> readAll(const char* path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}
}  // namespace

int main() {
  struct Game {
    const char* id;
    const char* romPath;
  };
  const Game games[] = {
      {"ff5", "FF5SNES/Final Fantasy V (Japan).sfc"},
      {"ff6", "FF6SNES/Final Fantasy VI (Japan).sfc"},
      {"ct", "CTSNES/Chrono Trigger (USA).sfc"},
  };
  for (const Game& game : games) {
    const std::vector<std::uint8_t> rom = readAll(game.romPath);
    if (rom.empty()) {
      std::printf("%s: no fixture\n", game.id);
      continue;
    }
    const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
    if (driver == nullptr || driver->decodeRomSoundEffect == nullptr) {
      std::printf("%s: no sound-effect driver\n", game.id);
      continue;
    }
    akseq::codec::snes::SnesImportOptions sfxOptions;
    sfxOptions.reverbType = 7;
    sfxOptions.convertSwellsToExpressionFade = true;
    std::string detail;
    auto bank = akseq::play::buildSnesResidentSfxBankForImport(game.id, rom, &detail);
    std::printf("%s: bank %u rows\n", game.id,
                bank ? static_cast<unsigned>(bank->articulationCount()) : 0u);
    if (bank == nullptr || bank->empty()) continue;

    const auto effects = driver->listSoundEffects(rom);
    std::size_t affectedEffects = 0;
    std::size_t affectedNotes = 0;
    std::size_t totalNotes = 0;
    std::size_t decoded = 0;
    std::printf("%s: %zu effects listed\n", game.id, effects.size());
    for (const auto& row : effects) {
      const auto effect = driver->decodeRomSoundEffect(rom, row.index, sfxOptions);
      if (!effect.ok()) continue;
      ++decoded;
      std::int32_t lastTick = 0;
      std::size_t notes = 0;
      std::size_t wrapped = 0;
      std::size_t high = 0;  // notes whose register AT the row ceiling (the wrap actually biting)
      for (const auto& track : effect.value.tracks) {
        int program = -1;
        for (const auto& e : track.events) {
          if (e.opcode == 0xA1) {
            program = e.operand;
            continue;
          }
          if (e.category != akseq::codec::akao::Category::Note) continue;
          ++notes;
          lastTick = std::max(lastTick, e.tick + e.duration);
          if (program < 0) continue;
          const std::size_t articulation = bank->articulationForProgram(program);
          if (articulation >= bank->articulationCount()) continue;
          const auto& art = bank->articulations[articulation];
          const double semitones =
              static_cast<double>(e.key - art.unityKey) + art.fineTuneCents / 100.0;
          const long oldValue =
              std::lround(4096.0 * std::pow(2.0, semitones / 12.0));  // kPitchUnity at 44100
          const long oldRegister = oldValue >= 0x4000 ? (oldValue & 0x3FFF) : oldValue;
          const std::uint16_t newRegister = bank->pitchFor(e.key, articulation, 44100, true);
          const std::uint16_t limit =
              akseq::chip::spu::snesStepLimit(art.storedRateHz, 44100);
          ++totalNotes;
          if (oldRegister != static_cast<long>(newRegister)) ++wrapped;
          if (newRegister >= limit) ++high;
        }
      }
      if (wrapped != 0) {
        ++affectedEffects;
        affectedNotes += wrapped;
        std::printf("%s CLAMP effect=%02X wrapped=%zu\n", game.id,
                    static_cast<unsigned>(row.index), wrapped);
      }
    }
    std::printf("%s SUMMARY decoded=%zu effects_with_moved_notes=%zu notes_moved=%zu of %zu\n",
                game.id, decoded, affectedEffects, affectedNotes, totalNotes);
  }
  return 0;
}
