// FF4 with-bank render probe: Fight 2 and effect 108, rendered through the REAL snapshot bank and the
// app's own player options, plus slot 0's raw 32 kHz PCM dumped for the FFT cross-check.
// Scratch tool for the 2026-10-27 pitch/linger audit; writes WAVs + PCM into scratch/ff4_audit/.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <memory>
#include <vector>

#ifndef AKSEQ_FF4_DIR
#define AKSEQ_FF4_DIR "FF4SNES"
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
  const std::vector<std::uint8_t> spc = readAll(AKSEQ_FF4_DIR "/13 Fight 2.spc");
  if (spc.empty()) { std::printf("no fixture\n"); return 1; }

  // THE BANK: the SPC route's own builder, exactly what the app loads for this file.
  std::string detail;
  auto bank = akseq::play::buildFf4SpcBankForImport(spc, &detail);
  std::printf("bank: %s\n", detail.c_str());
  if (bank == nullptr || bank->empty()) return 1;

  // SLOT 0's RAW 32 kHz PCM, for the content-f0 FFT.
  if (!bank->articulations.empty()) {
    // The bank's rows are articulations; the SPC builder maps them 1:1 to records. Raw 32k PCM lives in
    // the builder's rows, not the AkaoBank, so re-derive slot 0's PCM through the same decode: the
    // articulation's SPU block is 44.1k; instead dump the encoded SPU and let the FFT work on the RENDER.
    std::printf("articulations: %zu; first spuStart %u loop %u unityKey %d fine %d\n",
                bank->articulations.size(), bank->articulations[0].spuStart,
                bank->articulations[0].spuLoop, bank->articulations[0].unityKey,
                bank->articulations[0].fineTuneCents);
    for (std::size_t i = 0; i < bank->articulations.size() && i < 8; ++i) {
      std::printf("  art %zu: unity %d fine %d storedRateHz %u\n", i, bank->articulations[i].unityKey,
                  bank->articulations[i].fineTuneCents, bank->articulations[i].storedRateHz);
    }
  }

  auto decoded = akseq::codec::snes::decodeSpcToFf7(spc, {});
  if (!decoded.ok()) { std::printf("decode failed\n"); return 1; }

  // PER-TRACK SHAPE: where each track ends, whether it loops, and its loop point -- the numbers that
  // say whether a track walked past the loop into the ending.
  for (std::size_t t = 0; t < decoded.value.tracks.size(); ++t) {
    const auto& tr = decoded.value.tracks[t];
    std::int32_t lastTick = 0;
    for (const auto& e : tr.events) lastTick = std::max(lastTick, e.tick);
    std::printf("  track %zu: %zu events, lastTick %d\n", t, tr.events.size(), lastTick);
    std::size_t c8 = 0, c9 = 0;
    for (const auto& e : tr.events) {
      if (e.opcode == 0xC8) ++c8;
      if (e.opcode == 0xC9) ++c9;
    }
    std::printf("    loop markers: %zu x 0xC8, %zu x 0xC9; tail:", c8, c9);
    std::size_t shown = 0;
    for (auto it = tr.events.rbegin(); it != tr.events.rend() && shown < 6; ++it, ++shown) {
      std::printf(" [t%d %s]", it->tick, it->mnemonic);
    }
    std::printf("\n");
  }

  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.loop = false;
  options.bank = bank;
  options.snesAdditivePitchSlide = true;   // ui/playback.cpp's SNES-family rule
  options.snesPitchModulation = true;      // ui/playback.cpp's S-DSP-source rule
  akseq::play::Player player(decoded.value, options);
  const std::size_t rate = 44100;
  const std::size_t seconds = 65;
  options.loop = true;
  std::vector<std::int16_t> pcm(rate * 2 * seconds);
  // PER-FRAME VOICE TRAJECTORY (the same shape the Mesen oracle trace produces), for the full-song diff.
  {
    std::ofstream traj("C:/AI_WORK/Akao_Sequencer/scratch/ff4_audit/fight2_bank_traj.jsonl");
    traj << "{\"our\": true}\n";
    const std::size_t kChunk = 735;  // 60 Hz
    std::vector<std::int16_t> chunk(kChunk * 2);
    const std::size_t chunks = rate * seconds / kChunk;
    for (std::size_t c = 0; c < chunks; ++c) {
      player.render(chunk.data(), kChunk);
      // render() renders 735 frames per call; sample the registers once per call
      const double t = static_cast<double>(c * kChunk) / rate;
      for (std::size_t v = 0; v < 8; ++v) {
        traj << "[" << static_cast<std::uint64_t>(t * 60.0988) << "," << player.voicePitch(v) << ","
             << player.voiceStatus(v).level << "," << v << "]\n";
      }
    }
  }
  // SOLO TRACK 1 (the channel the user reports the lingering note on): every other track muted, so the
  // WAV has ONE instrument line and the f0 comparison against the oracle's soloed channel is meaningful.
  {
    akseq::play::Player solo(decoded.value, options);
    solo.setMutedTracks(0xFEu);  // bits 1..7 muted; track 0 (channel 1) stays
    std::vector<std::int16_t> soloPcm(rate * 2 * 60);
    solo.render(soloPcm.data(), rate * 60);
    writeWav("C:/AI_WORK/Akao_Sequencer/scratch/ff4_audit/fight2_track1.wav", soloPcm, 44100);
  }

  // A SECOND PLAYER for the WAV (the trajectory pass consumed the first).
  {
    akseq::play::Player player2(decoded.value, options);
    std::vector<std::int16_t> pcm(rate * 2 * seconds);
    player2.render(pcm.data(), rate * seconds);
    writeWav("C:/AI_WORK/Akao_Sequencer/scratch/ff4_audit/fight2_bank.wav", pcm, 44100);
  }
  std::printf("wrote scratch/ff4_audit/fight2_bank.wav (%.0f s)\n", static_cast<double>(seconds));

  // PER-TRACK LEVELS FOR SEVERAL SONGS: does the 0xDC multiplier fix generalise? Each track is rendered
  // soloed through that song's own SPC bank and its RMS printed, so the pattern can be compared with the
  // cartridge's per-channel RMS from spcplay (solo_channels).
  for (const char* songName : {"01 The Prelude.spc", "04 Theme of Love.spc", "02 Red Wings.spc",
                               "03 Kingdom Baron.spc"}) {
    const std::vector<std::uint8_t> songBytes =
        readAll((std::string(AKSEQ_FF4_DIR) + "/" + songName).c_str());
    if (songBytes.empty()) continue;
    auto songBank = akseq::play::buildFf4SpcBankForImport(songBytes, &detail);
    auto songSeq = akseq::codec::snes::decodeSpcToFf7(songBytes, {});
    if (songBank == nullptr || !songSeq.ok()) continue;
    std::printf("LEVELS %s", songName);
    for (std::uint64_t track = 0; track < songSeq.value.tracks.size() && track < 8; ++track) {
      akseq::play::PlayerOptions levelOptions = options;
      levelOptions.bank = songBank;
      akseq::play::Player levelPlayer(songSeq.value, levelOptions);
      levelPlayer.setMutedTracks(~(std::uint64_t{1} << track) & 0xFFu);
      std::vector<std::int16_t> levelPcm(rate * 2 * 20);
      levelPlayer.render(levelPcm.data(), rate * 20);
      double sum = 0.0;
      for (std::size_t i = 0; i < levelPcm.size(); ++i) sum += static_cast<double>(levelPcm[i]) * levelPcm[i];
      const double rms = std::sqrt(sum / static_cast<double>(levelPcm.size()));
      std::printf(" %.0f", rms);
    }
    std::printf("\n");
  }

  // THE PRELUDE, soloed channel 1, for the second-song check of the pitch calibration.
  {
    const std::vector<std::uint8_t> prelude = readAll(AKSEQ_FF4_DIR "/01 The Prelude.spc");
    if (!prelude.empty()) {
      auto preludeBank = akseq::play::buildFf4SpcBankForImport(prelude, &detail);
      auto preludeSeq = akseq::codec::snes::decodeSpcToFf7(prelude, {});
      if (preludeBank != nullptr && preludeSeq.ok()) {
        akseq::play::PlayerOptions preludeOptions = options;
        preludeOptions.bank = preludeBank;
        akseq::play::Player preludePlayer(preludeSeq.value, preludeOptions);
        preludePlayer.setMutedTracks(0xFEu);
        std::vector<std::int16_t> preludePcm(rate * 2 * 20);
        preludePlayer.render(preludePcm.data(), rate * 20);
        writeWav("C:/AI_WORK/Akao_Sequencer/scratch/ff4_audit/prelude_track1.wav", preludePcm, 44100);
        std::printf("wrote prelude_track1.wav\n");
      }
    }
  }

  // THE PRELUDE'S THREE HARP LAYERS, EACH SOLOED (the user's MML: master at v*.75 on channel 1,
  // delayed at v*.50 on channel 7, quieter delayed at v*.25 on channel 8 -- three TRACKS, not reverb).
  {
    const std::vector<std::uint8_t> prelude = readAll(AKSEQ_FF4_DIR "/01 The Prelude.spc");
    if (!prelude.empty()) {
      auto preludeBank = akseq::play::buildFf4SpcBankForImport(prelude, &detail);
      auto preludeSeq = akseq::codec::snes::decodeSpcToFf7(prelude, {});
      if (preludeBank != nullptr && preludeSeq.ok()) {
        for (std::uint64_t track = 0; track < 8; ++track) {
          akseq::play::PlayerOptions soloOptions = options;
          soloOptions.bank = preludeBank;
          akseq::play::Player soloPlayer(preludeSeq.value, soloOptions);
          soloPlayer.setMutedTracks(~(std::uint64_t{1} << track) & 0xFFu);
          std::vector<std::int16_t> soloPcm(rate * 2 * 20);
          soloPlayer.render(soloPcm.data(), rate * 20);
          double sum = 0.0;
          std::size_t n = 0;
          for (std::size_t i = 0; i < soloPcm.size(); ++i) {
            sum += static_cast<double>(soloPcm[i]) * soloPcm[i];
            ++n;
          }
          const double rms = n ? std::sqrt(sum / static_cast<double>(n)) : 0.0;
          if (track == 0 || track == 6 || track == 7) {
            std::printf("    track %llu volume/expression events:",
                        static_cast<unsigned long long>(track));
            std::size_t shown = 0;
            for (const auto& e : preludeSeq.value.tracks[track].events) {
              if ((e.opcode == 0xA3 || e.opcode == 0xA8 || e.opcode == 0xA9) && shown < 8) {
                std::printf(" [t%d op%02X a%d b%d]", e.tick, e.opcode, e.raw[0], e.raw[1]);
                ++shown;
              }
            }
            std::printf("\n");
          }
          std::printf("  prelude track %llu soloed: rms %.1f\n",
                      static_cast<unsigned long long>(track), rms);
          if (track == 0 || track == 6 || track == 7) {
            const std::string path = "C:/AI_WORK/Akao_Sequencer/scratch/ff4_audit/prelude_t" +
                                     std::to_string(track) + ".wav";
            writeWav(path.c_str(), soloPcm, 44100);
          }
        }
      }
    }
  }

  // Effect 108, same treatment.
  const std::vector<std::uint8_t> rom = readAll(AKSEQ_FF4_DIR "/Final Fantasy IV (Japan).sfc");
  const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
  if (driver != nullptr && driver->decodeRomSoundEffect != nullptr) {
    akseq::codec::snes::SnesImportOptions sfxOptions;
    sfxOptions.reverbType = 7;
    sfxOptions.convertSwellsToExpressionFade = true;
    // THE EFFECTS WITH $D6, so the pitch bends can be compared against the cartridge: a tonal one
    // (63, amp $34) is what the f0 tracer can actually read; 108's dive is noise-dominated.
    for (const int effectIndex : {36, 45, 63, 92, 108}) {
      auto effect = driver->decodeRomSoundEffect(rom, effectIndex, sfxOptions);
      if (!effect.ok()) continue;
      auto sfxBank = akseq::play::buildSnesResidentSfxBankForImport("ff4", rom, &detail);
      akseq::play::PlayerOptions sfxPlayerOptions;
      sfxPlayerOptions.sampleRate = 44100;
      sfxPlayerOptions.loop = false;
      sfxPlayerOptions.bank = sfxBank;
      sfxPlayerOptions.snesAdditivePitchSlide = true;
      sfxPlayerOptions.snesPitchModulation = true;
      akseq::play::Player sfxPlayer(effect.value, sfxPlayerOptions);
      std::vector<std::int16_t> sfxPcm(rate * 2 * 6);
      sfxPlayer.render(sfxPcm.data(), rate * 6);
      const std::string sfxPath = "C:/AI_WORK/Akao_Sequencer/scratch/ff4_audit/sfx" +
                                  std::to_string(effectIndex) + "_ours.wav";
      writeWav(sfxPath.c_str(), sfxPcm, 44100);
      std::printf("wrote %s\n", sfxPath.c_str());
    }
  }
  return 0;
}
