// CT effect event dump: decode the named effects and print every event plus the envelope-related
// model facts, so an audio defect can be attributed to a decoder decision. Scratch tool.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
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
}  // namespace

int main(int argc, char** argv) {
  const std::vector<std::uint8_t> rom = readAll(AKSEQ_CT_DIR "/Chrono Trigger (USA).sfc");
  if (rom.empty()) { std::printf("no fixture\n"); return 1; }
  const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
  if (driver == nullptr || driver->decodeRomSoundEffect == nullptr) return 1;

  akseq::codec::snes::SnesImportOptions sfxOptions;
  sfxOptions.reverbType = 7;
  sfxOptions.convertSwellsToExpressionFade = true;

  for (int a = 1; a < argc; ++a) {
    const int id = std::strtol(argv[a], nullptr, 16);
    const auto effect = driver->decodeRomSoundEffect(rom, id, sfxOptions);
    if (!effect.ok()) { std::printf("EFFECT %02X decode-failed\n", id); continue; }
    std::printf("\nEFFECT %02X-BEGIN\n", id);
    for (const std::string& line : effect.value.diagnostics) {
      std::printf("DIAG %s\n", line.c_str());
    }
    for (const auto& decay : effect.value.driverExpressionDecays) {
      std::printf("DECAY tick=%d track=%u from=%u to=%u len=%u\n", decay.tick,
                  static_cast<unsigned>(decay.track), static_cast<unsigned>(decay.from),
                  static_cast<unsigned>(decay.to), static_cast<unsigned>(decay.length));
    }
    for (const auto& slide : effect.value.driverPitchSlides) {
      std::printf("SLIDE tick=%d track=%u len=%u base=%u from=%u to=%u\n", slide.tick,
                  static_cast<unsigned>(slide.track), static_cast<unsigned>(slide.length),
                  static_cast<unsigned>(slide.base), static_cast<unsigned>(slide.from),
                  static_cast<unsigned>(slide.to));
    }
    for (std::size_t t = 0; t < effect.value.tracks.size(); ++t) {
      for (const auto& e : effect.value.tracks[t].events) {
        std::printf("t=%zu tick=%d op=%02X %-24s raw=%02X %02X %02X operand=%d key=%d dur=%d\n",
                    t, e.tick, e.opcode, e.mnemonic, e.raw[0], e.raw[1], e.raw[2], e.operand,
                    e.key, e.duration);
      }
    }
    std::printf("EFFECT %02X-END\n", id);

    // AND THE PLAYER'S OWN VOICE ENVELOPE: render with the app's effect options and print each
    // voice's level/step every 5 ms, so an audible-shape defect can be attributed to the exact cue
    // law that produced it.
    std::string detail;
    auto bank = akseq::play::buildSnesResidentSfxBankForImport("ct", rom, &detail);
    if (bank == nullptr || bank->empty()) continue;
    std::printf("BANKROWS %u\n", static_cast<unsigned>(bank->articulationCount()));
    for (std::size_t row = 0; row < bank->articulationCount(); ++row) {
      const auto& art = bank->articulations[row];
      std::printf("BANKROW %zu adsr=[%d %d %d %d %d %d %d %d] unity=%d fine=%d rate=%u\n", row,
                  art.adsrFields[0], art.adsrFields[1], art.adsrFields[2], art.adsrFields[3],
                  art.adsrFields[4], art.adsrFields[5], art.adsrFields[6], art.adsrFields[7],
                  static_cast<int>(art.unityKey), static_cast<int>(art.fineTuneCents),
                  static_cast<unsigned>(art.storedRateHz));
    }
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.loop = false;
    options.bank = bank;
    options.pitchRange = akseq::play::PitchRange::WrapSnes;
    options.snesAdditivePitchSlide = true;
    options.snesPitchModulation = true;
    akseq::play::Player player(effect.value, options);
    const std::size_t rate = 44100;
    const std::size_t chunk = rate / 200;  // 5 ms
    std::printf("PLAYER %02X voice level per 5ms (v0..v7, '.' = 0):\n", id);
    for (std::size_t c = 0; c < rate / chunk && c < 500; ++c) {
      std::vector<std::int16_t> pcm(chunk * 2);
      player.render(pcm.data(), chunk);
      std::printf("P %02X %03llu", id, static_cast<unsigned long long>(c * 5));
      for (std::size_t v = 0; v < 8; ++v) {
        const unsigned level = player.voiceStatus(v).level;
        if (level != 0) std::printf(" v%zu=%u", v, level);
      }
      std::printf("\n");
    }
    // AND VARIANTS: as decoded, without the reverb events, and without the reverb+sustain-rate
    // events, so the audible difference can be attributed to one law at a time.
    const std::filesystem::path soloDir = "C:/AI_WORK/Akao_Sequencer/scratch/ct_audit/solo";
    std::filesystem::create_directories(soloDir);
    for (const int variantMode : {0, 1, 2}) {
      akseq::codec::akao::Sequence variant = effect.value;
      if (variantMode >= 1) {
        for (auto& track : variant.tracks) {
          std::vector<akseq::codec::akao::Event> kept;
          for (const auto& e : track.events) {
            const bool reverb = e.opcode == 0xC2 || e.opcode == 0xEA || e.opcode == 0xC3;
            const bool sustainRate = variantMode >= 2 && e.opcode == 0xB1;
            if (reverb || sustainRate) continue;
            kept.push_back(e);
          }
          track.events = std::move(kept);
        }
      }
      akseq::play::Player vPlayer(variant, options);
      const std::size_t vSeconds = 6;
      std::vector<std::int16_t> vPcm(rate * 2 * vSeconds);
      vPlayer.render(vPcm.data(), rate * vSeconds);
      char path[160];
      std::snprintf(path, sizeof path, "%s/sfx%02X_var%d.wav", soloDir.string().c_str(), id,
                    variantMode);
      std::ofstream out(path, std::ios::binary);
      const std::uint32_t dataSize = static_cast<std::uint32_t>(vPcm.size() * 2);
      out.write("RIFF", 4);
      std::uint32_t v = 36 + dataSize; out.write(reinterpret_cast<const char*>(&v), 4);
      out.write("WAVEfmt ", 8);
      v = 16; out.write(reinterpret_cast<const char*>(&v), 4);
      std::uint16_t u = 1; out.write(reinterpret_cast<const char*>(&u), 2);
      u = 2; out.write(reinterpret_cast<const char*>(&u), 2);
      v = static_cast<std::uint32_t>(rate); out.write(reinterpret_cast<const char*>(&v), 4);
      v = static_cast<std::uint32_t>(rate * 4); out.write(reinterpret_cast<const char*>(&v), 4);
      u = 4; out.write(reinterpret_cast<const char*>(&u), 2);
      u = 16; out.write(reinterpret_cast<const char*>(&u), 2);
      out.write("data", 4);
      out.write(reinterpret_cast<const char*>(&v), 4); v = dataSize;
      out.seekp(40); out.write(reinterpret_cast<const char*>(&v), 4);
      out.write(reinterpret_cast<const char*>(vPcm.data()), static_cast<std::streamsize>(dataSize));
      std::printf("VARWAV %02X variant %d -> %s\n", id, variantMode, path);
    }

    // AND EACH TRACK SOLOED, so a beat between voices can be told from an envelope law.
    for (std::uint64_t track = 0; track < effect.value.tracks.size() && track < 8; ++track) {
      akseq::play::Player solo(effect.value, options);
      solo.setMutedTracks(~(std::uint64_t{1} << track) & 0xFFu);
      const std::size_t soloSeconds = 6;
      std::vector<std::int16_t> soloPcm(rate * 2 * soloSeconds);
      solo.render(soloPcm.data(), rate * soloSeconds);
      char path[160];
      std::snprintf(path, sizeof path, "%s/sfx%02X_t%llu.wav", soloDir.string().c_str(), id,
                    static_cast<unsigned long long>(track));
      std::ofstream out(path, std::ios::binary);
      const std::uint32_t dataSize = static_cast<std::uint32_t>(soloPcm.size() * 2);
      out.write("RIFF", 4);
      std::uint32_t v = 36 + dataSize; out.write(reinterpret_cast<const char*>(&v), 4);
      out.write("WAVEfmt ", 8);
      v = 16; out.write(reinterpret_cast<const char*>(&v), 4);
      std::uint16_t u = 1; out.write(reinterpret_cast<const char*>(&u), 2);
      u = 2; out.write(reinterpret_cast<const char*>(&u), 2);
      v = static_cast<std::uint32_t>(rate); out.write(reinterpret_cast<const char*>(&v), 4);
      v = static_cast<std::uint32_t>(rate * 4); out.write(reinterpret_cast<const char*>(&v), 4);
      u = 4; out.write(reinterpret_cast<const char*>(&u), 2);
      u = 16; out.write(reinterpret_cast<const char*>(&u), 2);
      out.write("data", 4);
      out.write(reinterpret_cast<const char*>(&v), 4); v = dataSize;
      out.seekp(40); out.write(reinterpret_cast<const char*>(&v), 4);
      out.write(reinterpret_cast<const char*>(soloPcm.data()),
                static_cast<std::streamsize>(dataSize));
      std::printf("SOLOWAV %02X track %llu -> %s\n", id,
                  static_cast<unsigned long long>(track), path);
    }
  }
  return 0;
}
