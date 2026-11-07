// Akao Sequencer — the SuzukiSnes headless render probe (docs/134 follow-up).
//
// Fixture-gated on SD3SNES/ + SMRPGSNES/ (clean SKIP, exit 3, without them). The whole
// input path, headless: decode -> bank (true maps) -> bridge (true maps) -> Player ->
// 16-bit WAV on disk, one SMRPG song with a populated zero-page kit and one SD3 song with
// its two-entry kit. This is the binary the spcplay audio oracle A/Bs against — the
// full-mix render of exactly what the app plays, no GUI.
//
// Assertions are sanity-level (non-silent renders, kits mapped); the WAVs and the printed
// trajectory are the measurement.

#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/codec/snes/suzuki_to_akao.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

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

void writeWav(const std::string& path, const std::vector<std::int16_t>& pcm, std::uint32_t rate) {
  std::ofstream out(path, std::ios::binary);
  const std::uint32_t dataSize = static_cast<std::uint32_t>(pcm.size() * 2);
  out.write("RIFF", 4);
  std::uint32_t v = 36 + dataSize;
  out.write(reinterpret_cast<const char*>(&v), 4);
  out.write("WAVE", 4);
  out.write("fmt ", 4);
  v = 16;  // fmt chunk size (4 bytes — a 2-byte write here shifts every later field)
  out.write(reinterpret_cast<const char*>(&v), 4);
  std::uint16_t u = 1;  // PCM
  out.write(reinterpret_cast<const char*>(&u), 2);
  u = 2;  // channels
  out.write(reinterpret_cast<const char*>(&u), 2);
  v = rate;
  out.write(reinterpret_cast<const char*>(&v), 4);
  v = rate * 4;
  out.write(reinterpret_cast<const char*>(&v), 4);
  u = 4;
  out.write(reinterpret_cast<const char*>(&u), 2);
  u = 16;
  out.write(reinterpret_cast<const char*>(&u), 2);
  out.write("data", 4);
  out.write(reinterpret_cast<const char*>(&v), 4);
  v = dataSize;
  out.seekp(40);
  out.write(reinterpret_cast<const char*>(&v), 4);
  out.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(dataSize));
}

// Decode -> bank -> bridge -> render. Returns the RMS of the render; prints the path's shape.
double renderSong(const std::string& spcPath, const std::string& wavPath, int seconds) {
  namespace snes = akseq::codec::snes;
  namespace play = akseq::play;
  bool ok = false;
  const auto spc = readFile(spcPath, &ok);
  if (!ok) {
    std::printf("  unreadable: %s\n", spcPath.c_str());
    ++g_failures;
    return 0.0;
  }
  auto decoded = snes::decodeSuzukiSpc(spc, snes::SuzukiDecodeOptions{});
  if (!decoded.ok()) {
    std::printf("  decode failed: %s\n", decoded.error.detail.c_str());
    ++g_failures;
    return 0.0;
  }
  snes::SuzukiSong song = decoded.value;
  // AKSEQ_SOLO_TRACK=N: zero every other track's events before the bridge, so the render is
  // one voice — the spcplay oracle solo_channels A/B needs both sides down to one line.
  if (const char* solo = std::getenv("AKSEQ_SOLO_TRACK"); solo != nullptr) {
    const int keep = std::atoi(solo);
    for (std::size_t t = 0; t < song.sequence.tracks.size(); ++t) {
      if (static_cast<int>(t) != keep) song.sequence.tracks[t].events.clear();
    }
    std::printf("  solo track %d\n", keep);
  }
  std::string bankDetail;
  play::SuzukiBankMaps maps;
  auto bank = play::buildSuzukiSpcBankForImport(spc, song, &maps, &bankDetail);
  std::printf("  bank: %s\n", bankDetail.c_str());
  check(bank != nullptr && !bank->articulations.empty(), "bank built: " + spcPath);
  if (bank == nullptr) return 0.0;

  snes::SuzukiTargetOptions bridge;
  bridge.programMap = &maps.programMap;
  bridge.kitRow = &maps.kitRow;
  bridge.kitKey = &maps.kitKey;
  bridge.kitVolume = &maps.kitVolume;
  bridge.kitPan = &maps.kitPan;
  bridge.programVolume = &maps.programVolume;
  bridge.loopStartTick = song.loopsForever ? song.loopTick : -1;
  bridge.loopEndTick = song.loopsForever ? song.loopEndTick : -1;
  bridge.headTempoPeriod = snes::suzukiTempoPeriodFor(0x81);
  const auto bridged = snes::suzukiToAkao(song.sequence, bridge);
  for (const auto& line : bridged.tally) {
    if (line.find("bridge:") == 0 || line.find("echo") != std::string::npos ||
        line.find("slur") != std::string::npos || line.find("$FC") != std::string::npos) {
      std::printf("    tally: %s\n", line.c_str());
    }
  }

  play::PlayerOptions options;
  options.sampleRate = 44100;
  options.loop = false;
  options.bank = bank;
  options.snesAdditivePitchSlide = true;
  options.snesPitchModulation = true;
  play::Player player(bridged.sequence, options);
  const std::size_t rate = 44100;
  std::vector<std::int16_t> pcm(rate * 2 * static_cast<std::size_t>(seconds));
  player.render(pcm.data(), rate * seconds);
  writeWav(wavPath, pcm, rate);
  double sum = 0.0;
  double peak = 0.0;
  for (std::int16_t s : pcm) {
    sum += static_cast<double>(s) * s;
    peak = std::max(peak, std::abs(static_cast<double>(s)));
  }
  const double rms = std::sqrt(sum / static_cast<double>(pcm.size()));
  std::printf("  render: %s rms=%.1f peak=%.0f\n", wavPath.c_str(), rms, peak);
  return rms;
}

}  // namespace

#ifndef AKSEQ_SD3_DIR
#define AKSEQ_SD3_DIR "SD3SNES"
#endif
#ifndef AKSEQ_SMRPG_DIR
#define AKSEQ_SMRPG_DIR "SMRPGSNES"
#endif

int main(int argc, char** argv) {
  namespace fs = std::filesystem;
  const fs::path sd3Dir{AKSEQ_SD3_DIR};
  const fs::path smrpgDir{AKSEQ_SMRPG_DIR};
  if (!fs::is_directory(sd3Dir) || !fs::is_directory(smrpgDir)) {
    std::printf("SKIP: SD3SNES/ or SMRPGSNES/ is absent\n");
    return 3;
  }
  // An optional output directory (the oracle A/B writes the WAVs somewhere readable).
  const std::string outDir = argc > 1 ? argv[1] : std::string(".");
  const std::string sd3Song = argc > 2 ? argv[2] : "101 Not Awaken";
  const std::string smrpgSong = argc > 3 ? argv[3] : "101 Happy Adventure, Delightful Adventure";
  std::printf("== SMRPG: 101 Happy Adventure, Delightful Adventure ==\n");
  const double rmsSmrpg =
      renderSong((smrpgDir / (smrpgSong + ".spc")).string(),
                 outDir + "/suzuki_smrpg_render.wav", 30);
  std::printf("== SD3: 101 Not Awaken ==\n");
  const double rmsSd3 = renderSong((sd3Dir / (sd3Song + ".spc")).string(),
                                   outDir + "/suzuki_sd3_render.wav", 30);
  check(rmsSmrpg > 100.0, "SMRPG render is audible");
  check(rmsSd3 > 100.0, "SD3 render is audible");
  std::printf("%d failures\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
