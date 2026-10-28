// CT whole-set render probe: every resident sound effect decoded from the ROM and rendered through
// the app's own effect path (ui/shell.cpp openSnesSoundEffect + ui/playback.cpp applySourcePitchPolicy),
// for the audio comparison against the 183 Chrono Compendium oracle captures.
// Scratch tool for the 2026-10-28 CT round; writes WAVs into scratch/ct_audit/all/.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#ifndef AKSEQ_CT_DIR
#define AKSEQ_CT_DIR "CTSNES"
#endif

namespace {
std::vector<std::uint8_t> readAll(const char* path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

void writeWav(const char* path, const std::vector<std::int16_t>& pcm, std::uint32_t rate) {
  std::ofstream out(path, std::ios::binary);
  const std::uint32_t dataSize = static_cast<std::uint32_t>(pcm.size() * 2);
  out.write("RIFF", 4);
  std::uint32_t v = 36 + dataSize; out.write(reinterpret_cast<const char*>(&v), 4);
  out.write("WAVEfmt ", 8);
  v = 16; out.write(reinterpret_cast<const char*>(&v), 4);
  std::uint16_t u = 1; out.write(reinterpret_cast<const char*>(&u), 2);
  u = 2; out.write(reinterpret_cast<const char*>(&u), 2);
  v = rate; out.write(reinterpret_cast<const char*>(&v), 4);
  v = rate * 4; out.write(reinterpret_cast<const char*>(&v), 4);
  u = 4; out.write(reinterpret_cast<const char*>(&u), 2);
  u = 16; out.write(reinterpret_cast<const char*>(&u), 2);
  out.write("data", 4);
  out.write(reinterpret_cast<const char*>(&v), 4); v = dataSize;
  out.seekp(40); out.write(reinterpret_cast<const char*>(&v), 4);
  out.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(dataSize));
}
}  // namespace

int main() {
  const std::vector<std::uint8_t> rom = readAll(AKSEQ_CT_DIR "/Chrono Trigger (USA).sfc");
  if (rom.empty()) { std::printf("no fixture\n"); return 1; }
  const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
  if (driver == nullptr || driver->decodeRomSoundEffect == nullptr) {
    std::printf("no CT driver\n");
    return 1;
  }

  akseq::codec::snes::SnesImportOptions sfxOptions;
  sfxOptions.reverbType = 7;                       // ui/shell.cpp's effect-open options
  sfxOptions.convertSwellsToExpressionFade = true;

  std::string detail;
  auto bank = akseq::play::buildSnesResidentSfxBankForImport("ct", rom, &detail);
  std::printf("bank: %s\n", detail.c_str());
  if (bank == nullptr || bank->empty()) return 1;
  std::printf("BANKROWS %u\n", static_cast<unsigned>(bank->articulationCount()));
  for (std::size_t row = 0; row < bank->articulationCount(); ++row) {
    const auto& art = bank->articulations[row];
    std::printf("BANKROW %zu unityKey=%d fineCents=%d storedRate=%u octaveShift=%u octaveCopyOf=%d\n",
                row, art.unityKey, art.fineTuneCents,
                static_cast<unsigned>(art.storedRateHz),
                static_cast<unsigned>(art.octaveShift),
                static_cast<int>(art.octaveCopyOf));
  }

  const std::filesystem::path outDir = "C:/AI_WORK/Akao_Sequencer/scratch/ct_audit/all";
  std::filesystem::create_directories(outDir);

  const std::size_t rate = 44100;
  const std::size_t renderSeconds = 12;  // covers the longest non-looping effect; loopers fill it
  const std::size_t windowFrames = rate / 20;

  const auto effects = driver->listSoundEffects(rom);
  std::printf("effects listed: %zu\n", effects.size());
  std::printf("\nSFXSTATS-BEGIN\n");
  for (const auto& row : effects) {
    const auto effect = driver->decodeRomSoundEffect(rom, row.index, sfxOptions);
    if (!effect.ok()) {
      std::printf("SFXSTATS %02X decode-failed\n", static_cast<unsigned>(row.index));
      continue;
    }
    std::int32_t lastTick = 0;
    std::size_t events = 0;
    std::size_t notes = 0;
    std::size_t tempoEvents = 0;
    std::uint16_t tempoPeriod = 0;
    std::size_t volumeSets = 0;    // 0xA3
    std::size_t expressionSets = 0;  // 0xA8
    std::size_t fades = 0;         // 0xA9
    std::size_t noiseOn = 0;
    for (const auto& track : effect.value.tracks) {
      for (const auto& e : track.events) {
        ++events;
        lastTick = std::max(lastTick, e.tick);
        if (e.category == akseq::codec::akao::Category::Note) ++notes;
        if (e.opcode == 0xE8) {
          ++tempoEvents;
          tempoPeriod = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
        }
        if (e.opcode == 0xA3) ++volumeSets;
        if (e.opcode == 0xA8) ++expressionSets;
        if (e.opcode == 0xA9) ++fades;
        if (e.opcode == 0xD9 || e.opcode == 0xDA) ++noiseOn;
      }
    }
    std::printf(
        "SFXSTATS %02X events=%llu notes=%llu lastTick=%d "
        "period=%u vol=%llu expr=%llu fades=%llu noise=%llu slides=%llu\n",
        static_cast<unsigned>(row.index),
        static_cast<unsigned long long>(events),
        static_cast<unsigned long long>(notes), lastTick, static_cast<unsigned>(tempoPeriod),
        static_cast<unsigned long long>(volumeSets),
        static_cast<unsigned long long>(expressionSets),
        static_cast<unsigned long long>(fades),
        static_cast<unsigned long long>(noiseOn),
        static_cast<unsigned long long>(effect.value.driverPitchSlides.size()));

    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.loop = false;
    options.bank = bank;
    options.pitchRange = akseq::play::PitchRange::WrapSnes;  // the app's S-DSP path
    options.snesAdditivePitchSlide = true;
    options.snesPitchModulation = true;
    akseq::play::Player player(effect.value, options);
    std::vector<std::int16_t> pcm(rate * 2 * renderSeconds);
    player.render(pcm.data(), rate * renderSeconds);
    char path[160];
    std::snprintf(path, sizeof path, "%s/sfx%02X_ours.wav", outDir.string().c_str(), row.index);
    writeWav(path, pcm, 44100);

    // 50 ms non-overlapping RMS envelope + audible length, the same reduction the oracle side gets.
    std::vector<double> windowRms;
    const std::size_t frames = pcm.size() / 2;
    for (std::size_t start = 0; start + windowFrames <= frames; start += windowFrames) {
      double sum = 0.0;
      for (std::size_t i = 0; i < windowFrames; ++i) {
        const double l = pcm[(start + i) * 2];
        const double r = pcm[(start + i) * 2 + 1];
        sum += (l * l + r * r) * 0.5;
      }
      windowRms.push_back(std::sqrt(sum / static_cast<double>(windowFrames)));
    }
    double peak = 0.0;
    for (const double value : windowRms) peak = std::max(peak, value);
    std::size_t lastAudible = 0;
    for (std::size_t i = 0; i < windowRms.size(); ++i) {
      if (windowRms[i] >= 0.01 * peak) lastAudible = i + 1;
    }
    std::printf("SFXRMS %02X model_total=%.2f audible=%.2f peak=%.1f\n",
                static_cast<unsigned>(row.index),
                player.totalSeconds(), static_cast<double>(lastAudible) * 0.05, peak);
  }
  std::printf("SFXSTATS-END\n");
  std::printf("wrote %zu effect WAVs to scratch/ct_audit/all\n", effects.size());
  return 0;
}
