// FF4 with-bank render probe: Fight 2 and effect 108, rendered through the REAL snapshot bank and the
// app's own player options, plus slot 0's raw 32 kHz PCM dumped for the FFT cross-check.
// Scratch tool for the 2026-10-27 pitch/linger audit; writes WAVs + PCM into scratch/ff4_audit/.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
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

  // ===========================================================================
  // SOUND EFFECTS: the model's shape, our render, and its amplitude envelope
  // ===========================================================================
  const std::vector<std::uint8_t> rom = readAll(AKSEQ_FF4_DIR "/Final Fantasy IV (Japan).sfc");
  const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
  if (driver != nullptr && driver->decodeRomSoundEffect != nullptr) {
    akseq::codec::snes::SnesImportOptions sfxOptions;
    sfxOptions.reverbType = 7;
    sfxOptions.convertSwellsToExpressionFade = true;

    // (1) THE MODEL'S SHAPE FOR EVERY EFFECT, decode only. The tick count is the duration side of the
    // "effect 02 is faster than the cartridge" complaint; the fade counts are the "fade-ins are missing"
    // side. Printed as one machine-readable block so the duration experiment (oracle seconds versus
    // ticks at the model's tempo) can be done for all 126 effects rather than the one the report names.
    std::printf("\nSFXSTATS-BEGIN\n");
    for (const auto& row : driver->listSoundEffects(rom)) {
      const auto effect = driver->decodeRomSoundEffect(rom, row.index, sfxOptions);
      if (!effect.ok()) {
        std::printf("SFXSTATS %d decode-failed\n", row.index);
        continue;
      }
      std::int32_t lastTick = 0;
      std::size_t events = 0;
      std::size_t notes = 0;
      std::size_t tempoEvents = 0;
      std::size_t fadeEvents = 0;        // 0xA9 ramps
      std::size_t fadeTowardsLevel = 0;  // 0xA9 ramps whose target expression is non-zero (fade-IN shape)
      std::size_t expressionEvents = 0;  // 0xA8 sets
      std::uint16_t tempoPeriod = 0;
      for (const auto& track : effect.value.tracks) {
        for (const auto& e : track.events) {
          ++events;
          lastTick = std::max(lastTick, e.tick);
          if (e.category == akseq::codec::akao::Category::Note) ++notes;
          if (e.opcode == 0xE8) {
            ++tempoEvents;
            tempoPeriod = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
          }
          if (e.opcode == 0xA8) ++expressionEvents;
          if (e.opcode == 0xA9) {
            ++fadeEvents;
            if (e.raw[1] > 0) ++fadeTowardsLevel;
          }
        }
      }
      std::printf(
          "SFXSTATS %d tracks=%zu events=%zu notes=%zu lastTick=%d tempoEvents=%zu period=%u "
          "fades=%zu fade-in=%zu expression=%zu slides=%zu\n",
          row.index, effect.value.tracks.size(), events, notes, lastTick, tempoEvents, tempoPeriod,
          fadeEvents, fadeTowardsLevel, expressionEvents, effect.value.driverPitchSlides.size());
    }
    std::printf("SFXSTATS-END\n");

    // (2) THE DECODED EVENTS AND DRIVER SLIDES for the effects under audit, verbatim: the fade-in and
    // pitch-bend defects are questions about what the decoder produced, so the answer is the event list.
    for (const int effectIndex : {2, 11, 16, 21, 36, 43, 51, 52, 64, 80, 83, 91, 93, 98, 100, 107, 108, 113, 124}) {
      const auto effect = driver->decodeRomSoundEffect(rom, effectIndex, sfxOptions);
      if (!effect.ok()) continue;
      std::printf("\nSFXDUMP-%d-BEGIN\n", effectIndex);
      for (const std::string& line : effect.value.diagnostics) {
        std::printf("SFXDUMP-%d-DIAG %s\n", effectIndex, line.c_str());
      }
      for (const auto& decay : effect.value.driverExpressionDecays) {
        std::printf("SFXDUMP-%d-DECAY tick=%d track=%u from=%u to=%u length=%u\n", effectIndex,
                    decay.tick, static_cast<unsigned>(decay.track), static_cast<unsigned>(decay.from),
                    static_cast<unsigned>(decay.to), static_cast<unsigned>(decay.length));
      }
      for (const auto& slide : effect.value.driverPitchSlides) {
        std::printf("SFXDUMP-%d-SLIDE tick=%d track=%u length=%u base=%u from=%u to=%u\n", effectIndex,
                    slide.tick, static_cast<unsigned>(slide.track), static_cast<unsigned>(slide.length),
                    static_cast<unsigned>(slide.base), static_cast<unsigned>(slide.from),
                    static_cast<unsigned>(slide.to));
      }
      for (std::size_t t = 0; t < effect.value.tracks.size(); ++t) {
        for (const auto& e : effect.value.tracks[t].events) {
          std::printf("SFXDUMP-%d t=%zu tick=%d op=%02X %-22s raw=%02X %02X %02X operand=%d key=%d\n",
                      effectIndex, t, e.tick, e.opcode, e.mnemonic, e.raw[0], e.raw[1], e.raw[2],
                      e.operand, e.key);
        }
      }
      std::printf("SFXDUMP-%d-END\n", effectIndex);
    }

    // (3) THE RENDER + ITS 50 ms AMPLITUDE ENVELOPE, for every effect the audit compares against the
    // oracle. The WAV is what spc_f0/spc_f0_compare read; the JSON is what an amplitude check reads.
    for (const int effectIndex : {2, 36, 45, 63, 92, 108}) {
      const auto effect = driver->decodeRomSoundEffect(rom, effectIndex, sfxOptions);
      if (!effect.ok()) {
        std::printf("sfx %d: decode failed\n", effectIndex);
        continue;
      }
      auto sfxBank = akseq::play::buildSnesResidentSfxBankForImport("ff4", rom, &detail);
      akseq::play::PlayerOptions sfxPlayerOptions;
      sfxPlayerOptions.sampleRate = 44100;
      sfxPlayerOptions.loop = false;
      sfxPlayerOptions.bank = sfxBank;
      sfxPlayerOptions.snesAdditivePitchSlide = true;
      sfxPlayerOptions.snesPitchModulation = true;
      akseq::play::Player sfxPlayer(effect.value, sfxPlayerOptions);
      const std::size_t renderSeconds = 6;
      std::vector<std::int16_t> sfxPcm(rate * 2 * renderSeconds);
      sfxPlayer.render(sfxPcm.data(), rate * renderSeconds);
      const std::string sfxPath = "C:/AI_WORK/Akao_Sequencer/scratch/ff4_audit/sfx" +
                                  std::to_string(effectIndex) + "_ours.wav";
      writeWav(sfxPath.c_str(), sfxPcm, 44100);
      std::printf("wrote %s (model totalSeconds %.3f)\n", sfxPath.c_str(), sfxPlayer.totalSeconds());

      // 50 ms non-overlapping RMS windows. Audible length = the end of the last window whose RMS is at
      // least 1% of the largest window's - the same reduction the oracle side applies, so the two
      // "seconds" numbers mean the same thing.
      const std::size_t windowFrames = rate / 20;
      std::vector<double> windowRms;
      const std::size_t frames = sfxPcm.size() / 2;
      for (std::size_t start = 0; start + windowFrames <= frames; start += windowFrames) {
        double sum = 0.0;
        for (std::size_t i = 0; i < windowFrames; ++i) {
          const double l = sfxPcm[(start + i) * 2];
          const double r = sfxPcm[(start + i) * 2 + 1];
          sum += (l * l + r * r) * 0.5;
        }
        windowRms.push_back(std::sqrt(sum / static_cast<double>(windowFrames)));
      }
      double maxWindowRms = 0.0;
      for (const double value : windowRms) maxWindowRms = std::max(maxWindowRms, value);
      std::size_t lastAudible = 0;
      for (std::size_t i = 0; i < windowRms.size(); ++i) {
        if (windowRms[i] >= 0.01 * maxWindowRms) lastAudible = i + 1;
      }
      const double audibleSeconds = static_cast<double>(lastAudible * windowFrames) / rate;
      const std::string rmsPath = "C:/AI_WORK/Akao_Sequencer/scratch/ff4_audit/sfx" +
                                  std::to_string(effectIndex) + "_ours_rms.json";
      {
        std::ofstream out(rmsPath);
        out << "{\"effect\":" << effectIndex << ",\"window_ms\":50,\"rate\":44100"
            << ",\"model_total_seconds\":" << sfxPlayer.totalSeconds()
            << ",\"audible_seconds\":" << audibleSeconds
            << ",\"max_window_rms\":" << maxWindowRms << ",\"rms\":[";
        for (std::size_t i = 0; i < windowRms.size(); ++i) {
          if (i != 0) out << ",";
          out << windowRms[i];
        }
        out << "]}\n";
      }
      std::printf("SFXRMS %d model_total=%.3f audible=%.3f max_window_rms=%.1f rms_json=%s\n",
                  effectIndex, sfxPlayer.totalSeconds(), audibleSeconds, maxWindowRms,
                  rmsPath.c_str());
      // The first six windows, printed: the fade-in shape at a glance.
      std::printf("SFXRMS-FIRST %d", effectIndex);
      for (std::size_t i = 0; i < windowRms.size() && i < 8; ++i) {
        std::printf(" %.1f", windowRms[i]);
      }
      std::printf("\n");
    }

    // (6) THE GAIN-DECAY MODEL, EFFECT 16: render the model once as decoded and once with the
    // per-note expression decays removed, so the audible-length difference against the oracle can be
    // attributed to the decay approximation rather than to note timing.
    for (const int effectIndex : {16, 43, 51}) {
      const auto effect = driver->decodeRomSoundEffect(rom, effectIndex, sfxOptions);
      if (!effect.ok()) continue;
      auto bankDecay = akseq::play::buildSnesResidentSfxBankForImport("ff4", rom, &detail);
      for (const int variantMode : {0, 1, 2, 3, 4}) {
        // 0: as decoded; 1: without the per-note decay records; 2: without the $DD-derived ADSR events
        //    (the driver's key-on writes a FLAT ADSR with sustain rate 0, so a sound effect's voice HOLDS
        //    until the note ends; only the note envelope and the post-program GAIN decay shape it);
        // 3: decays kept, ADSR removed; 4: decays kept, only the B2 quick-cut release kept.
        akseq::codec::akao::Sequence variant = effect.value;
        if (variantMode == 1) variant.driverExpressionDecays.clear();
        if (variantMode >= 2) {
          const bool keepDecays = variantMode >= 3;
          if (!keepDecays) variant.driverExpressionDecays.clear();
          for (auto& track : variant.tracks) {
            std::vector<akseq::codec::akao::Event> kept;
            for (const auto& e : track.events) {
              const bool adsr = e.opcode == 0xB0 || e.opcode == 0xB1 || e.opcode == 0xB2 ||
                                e.opcode == 0xBB;
              const bool keep = !adsr || (variantMode == 4 && e.opcode == 0xB2);
              if (keep) kept.push_back(e);
            }
            track.events = std::move(kept);
          }
        }
        akseq::play::PlayerOptions decayOptions;
        decayOptions.sampleRate = 44100;
        decayOptions.loop = false;
        decayOptions.bank = bankDecay;
        decayOptions.pitchRange = akseq::play::PitchRange::WrapSnes;  // the app's S-DSP path
        decayOptions.snesAdditivePitchSlide = true;
        decayOptions.snesPitchModulation = true;
        akseq::play::Player decayPlayer(variant, decayOptions);
        std::vector<std::int16_t> decayPcm(rate * 2 * 10);
        decayPlayer.render(decayPcm.data(), rate * 10);
        const std::size_t windowFrames = rate / 20;
        std::vector<double> decayRms;
        for (std::size_t start = 0; start + windowFrames <= rate * 10; start += windowFrames) {
          double sum = 0.0;
          for (std::size_t i = 0; i < windowFrames; ++i) {
            const double l = decayPcm[(start + i) * 2];
            const double r = decayPcm[(start + i) * 2 + 1];
            sum += (l * l + r * r) * 0.5;
          }
          decayRms.push_back(std::sqrt(sum / static_cast<double>(windowFrames)));
        }
        const double decayPeak = *std::max_element(decayRms.begin(), decayRms.end());
        std::size_t lastAudible = 0;
        for (std::size_t i = 0; i < decayRms.size(); ++i) {
          if (decayRms[i] >= 0.01 * decayPeak) lastAudible = i + 1;
        }
        std::printf("SFXDECAY %d variant=%d model=%.2f audible=%.2f\n", effectIndex, variantMode,
                    decayPlayer.totalSeconds(), lastAudible * 0.05);
      }
    }

    {
      auto bankForAll = akseq::play::buildSnesResidentSfxBankForImport("ff4", rom, &detail);
      const auto allEffects = driver->listSoundEffects(rom);
      for (const auto& row : allEffects) {
        const auto effect = driver->decodeRomSoundEffect(rom, row.index, sfxOptions);
        if (!effect.ok()) continue;
        akseq::play::PlayerOptions allOptions;
        allOptions.sampleRate = 44100;
        allOptions.loop = false;
        allOptions.bank = bankForAll;
        allOptions.pitchRange = akseq::play::PitchRange::WrapSnes;  // the app's S-DSP path
        allOptions.snesAdditivePitchSlide = true;
        allOptions.snesPitchModulation = true;
        akseq::play::Player allPlayer(effect.value, allOptions);
        const std::size_t allSeconds = 12;  // covers the longest non-looping fixture (9.75 s)
        std::vector<std::int16_t> allPcm(rate * 2 * allSeconds);
        allPlayer.render(allPcm.data(), rate * allSeconds);
        char path[160];
        std::snprintf(path, sizeof path,
                      "C:/AI_WORK/Akao_Sequencer/scratch/ff4_audit/all/sfx%03d_ours.wav", row.index);
        writeWav(path, allPcm, 44100);
      }
      std::printf("wrote %zu effect WAVs for the whole-set comparison\n", allEffects.size());
      // (7) THE RESIDENT ROWS' TUNING AND THE HIGH-PITCH CEILING. Effect 80's notes are the user's
      // "clamped high pitches" example: print every resident row's tuning and the register effect 80's
      // notes ask for against the per-voice step limit the player applies.
      if (bankForAll != nullptr) {
        std::printf("BANKROWS %u\n", static_cast<unsigned>(bankForAll->articulationCount()));
        for (std::size_t row = 0; row < bankForAll->articulationCount(); ++row) {
          const auto& art = bankForAll->articulations[row];
          std::printf("BANKROW %zu unityKey=%d fineCents=%d storedRate=%u octaveShift=%u octaveCopyOf=%d\n",
                      row, art.unityKey, art.fineTuneCents,
                      static_cast<unsigned>(art.storedRateHz),
                      static_cast<unsigned>(art.octaveShift),
                      static_cast<int>(art.octaveCopyOf));
        }
        const auto effect80 = driver->decodeRomSoundEffect(rom, 80, sfxOptions);
        if (effect80.ok()) {
          const std::size_t articulation = bankForAll->articulationForProgram(2);
          std::printf("EFFECT80 articulation-for-program-2=%zu\n", articulation);
          for (const auto& track : effect80.value.tracks) {
            for (const auto& e : track.events) {
              if (e.category != akseq::codec::akao::Category::Note) continue;
              const std::uint16_t registerValue =
                  bankForAll->pitchFor(e.key, articulation, 44100, true);
              const std::uint16_t limit = akseq::chip::spu::snesStepLimit(
                  bankForAll->articulations[articulation].storedRateHz, 44100);
              std::printf("EFFECT80NOTE key=%d register=%u stepLimit=%u clamped=%d\n", e.key,
                          static_cast<unsigned>(registerValue), static_cast<unsigned>(limit),
                          registerValue >= limit ? 1 : 0);
            }
            break;
          }
        }
      }
      // (8) THE CLAMP CENSUS. How many notes of how many effects the OLD constant 0x3FFF wrap threshold
      // moved: the old value is this model's step formula (0x1000 * 2^(semitones/12) * 32000/44100) masked
      // at the constant, the new value is `pitchFor`'s row-rate ceiling. Notes where the two differ are
      // notes that used to bottom out and now play the pitch the cartridge plays.
      if (bankForAll != nullptr) {
        std::printf("CLAMPCENSUS begin\n");
        std::size_t affectedEffects = 0;
        std::size_t affectedNotes = 0;
        std::size_t totalNotes = 0;
        for (const auto& row : allEffects) {
          const auto effect = driver->decodeRomSoundEffect(rom, row.index, sfxOptions);
          if (!effect.ok()) continue;
          std::size_t wrapped = 0;
          for (const auto& track : effect.value.tracks) {
            int program = 0;
            for (const auto& e : track.events) {
              if (e.opcode == 0xA1) {
                program = e.operand;
                continue;
              }
              if (e.category != akseq::codec::akao::Category::Note) continue;
              const std::size_t articulation = bankForAll->articulationForProgram(program);
              const auto& art = bankForAll->articulations[articulation];
              const double semitones =
                  static_cast<double>(e.key - art.unityKey) + art.fineTuneCents / 100.0;
              const long oldValue =
                  std::lround(4096.0 * std::pow(2.0, semitones / 12.0));  // kPitchUnity * ratio at 44100
              const long oldRegister = oldValue >= 0x4000 ? (oldValue & 0x3FFF) : oldValue;
              const std::uint16_t newRegister = bankForAll->pitchFor(e.key, articulation, 44100, true);
              ++totalNotes;
              if (oldRegister != static_cast<long>(newRegister)) ++wrapped;
            }
          }
          if (wrapped != 0) {
            ++affectedEffects;
            affectedNotes += wrapped;
            std::printf("CLAMPCENSUS effect=%d notes=%zu\n", row.index, wrapped);
          }
        }
        std::printf("CLAMPCENSUS effects=%zu notes=%zu of %zu total\n", affectedEffects, affectedNotes,
                    totalNotes);
      }
    }
  }
  return 0;
}
