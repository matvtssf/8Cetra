// THE FF6 LFO AUDIT: every song's vibrato, native vs rendered, both convert modes.
//
// WHY THIS EXISTS. The user tested the ending theme and "a number of other songs" and heard the
// vibrato as far too slow and the delay landing far too late. This file is the audit that complaint
// deserves: for EVERY ROM song with a `$C9`, it computes what the FF6 cartridge would play (the
// delay in seconds at the song's own tick rate, the vibrato in Hz through the increment law) and
// what our conversion renders (the delay at the converted tempo's tick rate, the vibrato through
// the emitted code and the shape's loop), for both CONVERT and ARRANGE modes, and prints the table
// with the worst mismatches named. The convert-mode numbers are ASSERTED: the delay is an identity
// in the shared tick domain and the rate lands on FF7's grid, so drift in either law fails here.
//
// The laws, all cited in docs/82:
//   FF6 tick rate   = 0.8 x tempo operand  (the tempo law this importer ships: operand ~ BPM, 48 ppqn)
//   FF6 vibrato Hz  = increment x kFf6LfoStepHz / 131072, increment = max(4, ((rate+1)*256/depth) & ~3)
//   FF6 delay s     = delay / tick rate                     (the counter is decremented per tick)
//   render tick rate= period x kBpmPerPeriod x 0.8         (the player's own conversion)
//   render vibrato  = (6.25 x 39) / (code x loop)          (one table entry per `code` effects clocks)
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/akao_snes_v1.h"  // kBpmPerPeriod

namespace {

int g_failures = 0;

constexpr double kFf6LfoStepHz = 1910.0;        // akao_snes_v4_convert.h, measured on two songs
constexpr double kFf6PhaseWord = 131072.0;
constexpr double kFf7StepHz = 6.25 * 39.0;      // the player's rate law, times shape 6's loop
constexpr double kPlayerBpmPerPeriod = 0.0046511627906976744;  // kBpmPerPeriod

double ff6TickRate(double tempoOperand) { return 0.8 * tempoOperand; }

double ff6VibratoHz(int rate, int depth) {
  if (depth <= 0) return 0.0;
  int increment = ((rate & 0x3F) + 1) * 256 / depth;
  increment &= ~3;
  if (increment < 4) increment = 4;
  return static_cast<double>(increment) * kFf6LfoStepHz / kFf6PhaseWord;
}

double ff6Increment(int rate, int depth) {
  if (depth <= 0) return 0.0;
  int increment = ((rate & 0x3F) + 1) * 256 / depth;
  increment &= ~3;
  return increment < 4 ? 4.0 : static_cast<double>(increment);
}

struct Rendered {
  bool has = false;
  int delayTicks = 0;
  int rateCode = 0;
  int shape = 0;
  int depth = 0;
  double tempoPeriod = 0.0;
};

Rendered firstVibrato(const akseq::codec::akao::Sequence& seq) {
  Rendered out;
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode == 0xB4 && !out.has) {
        out.has = true;
        out.delayTicks = e.raw[0];
        out.rateCode = e.raw[1];
        out.shape = e.raw[2];
      } else if (e.opcode == 0xB5 && out.has && out.depth == 0) {
        out.depth = e.raw[0];
      } else if (e.opcode == 0xE8 && out.tempoPeriod == 0.0) {
        out.tempoPeriod = static_cast<double>(e.operand);
      }
    }
  }
  return out;
}

}  // namespace

int main() {
  std::printf("ff6_lfo_audit: every song's vibrato, native vs rendered\n");
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  const char* env = std::getenv("AKSEQ_FF6_ROM");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#ifdef AKSEQ_FF6_DIR
  const std::string path = env != nullptr ? env : AKSEQ_FF6_DIR "/Final Fantasy VI (Japan).sfc";
#else
  const std::string path = env != nullptr ? env : "FF6SNES/Final Fantasy VI (Japan).sfc";
#endif
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::printf("SKIP: no ROM at %s\n", path.c_str());
    return 3;
  }
  const std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(in)), {});

  using akseq::codec::snes::ff6RomSongAt;
  using akseq::codec::snes::Ff6RomSong;
  std::printf("  %-34s %7s %7s %7s %7s %7s %7s\n", "song", "op", "natHz", "conHz", "conDly%",
              "arrHz", "arrDly");
  int audited = 0;
  double worstRateError = 0.0;
  double worstDelayError = 0.0;
  std::string worstRateSong, worstDelaySong;
  for (int index = 0; ; ++index) {
    Ff6RomSong entry;
    if (!ff6RomSongAt(rom, index, &entry)) break;
    const auto raw = akseq::codec::snes::decodeFf6RomSong(rom, entry);
    if (!raw.ok()) continue;
    // The song's first tempo operand, and the first vibrato setting per song (the one a listener
    // would hear on the main theme's lead).
    double tempoOperand = 0.0;
    bool hasVibrato = false;
    int delay = 0, rate = 0, depth = 0;
    for (const auto& track : raw.value.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == 0xF0 && tempoOperand == 0.0) tempoOperand = e.raw[0];
      }
      if (!track.vibrato.empty() && !hasVibrato) {
        hasVibrato = true;
        delay = track.vibrato.front().delay;
        rate = track.vibrato.front().rate;
        depth = track.vibrato.front().depth;
      }
    }
    if (tempoOperand <= 0.0 || !hasVibrato) continue;
    ++audited;

    const double nativeHz = ff6VibratoHz(rate, depth);
    const double nativeTickRate = ff6TickRate(tempoOperand);
    const double nativeDelayS = static_cast<double>(delay) / nativeTickRate;

    // CONVERT mode: the faithful path.
    akseq::codec::snes::Ff6ConvertOptions convert;
    convert.replaceSoundbank = true;
    const auto converted = akseq::codec::snes::decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(index), convert);
    Rendered con;
    if (converted.ok()) con = firstVibrato(converted.value);
    const double conBpm = con.tempoPeriod * kPlayerBpmPerPeriod;
    const double conTickRate = conBpm * 0.8;
    const double conHz = con.has ? kFf7StepHz / (static_cast<double>(con.rateCode) * 2.0) : 0.0;
    const double conDelayS = con.has && conTickRate > 0 ? static_cast<double>(con.delayTicks) / conTickRate : 0.0;

    // ARRANGE mode: FF7's idiom on FF7's samples.
    akseq::codec::snes::Ff6ConvertOptions arrange;
    arrange.arrange = true;
    const auto arranged = akseq::codec::snes::decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(index), arrange);
    Rendered arr;
    if (arranged.ok()) arr = firstVibrato(arranged.value);
    const double arrBpm = arr.tempoPeriod * kPlayerBpmPerPeriod;
    const double arrTickRate = arrBpm * 0.8;
    const int arrLoop = arr.shape == 6 ? 39 : 2;  // the emitted shape's own loop entries
    const double arrHz = arr.has ? kFf7StepHz / (static_cast<double>(arr.rateCode) * arrLoop) : 0.0;
    const double arrDelayS = arr.has && arrTickRate > 0 ? static_cast<double>(arr.delayTicks) / arrTickRate : 0.0;

    const bool ending = std::strstr(entry.title, "Ending") != nullptr;
    if (ending || audited <= 12) {
      std::printf("  %-34s %7.0f %7.2f %7.2f %7.1f%% %7.2f %7.2fs\n", entry.title, tempoOperand,
                  nativeHz, conHz,
                  nativeDelayS > 0 ? 100.0 * (conDelayS - nativeDelayS) / nativeDelayS : 0.0,
                  arrHz, arrDelayS);
      std::printf("      %s: native delay %d ticks = %.2f s; convert emits d%d r%d s%d depth %d; "
                  "arrange emits d%d r%d s%d depth %d\n", entry.title, delay, nativeDelayS,
                  con.delayTicks, con.rateCode, con.shape, con.depth,
                  arr.delayTicks, arr.rateCode, arr.shape, arr.depth);
    }

    // THE ASSERTIONS (convert mode only: arrange's differences are its design).
    if (con.has && nativeHz > 0) {
      const double err = std::fabs(conHz - nativeHz) / nativeHz;
      if (err > worstRateError) {
        worstRateError = err;
        worstRateSong = entry.title;
      }
      if (err > 0.15) {
        std::printf("  FAIL %s: convert vibrato %.2f Hz vs native %.2f Hz (%.0f%%)\n",
                    entry.title, conHz, nativeHz, 100.0 * err);
        ++g_failures;
      }
      if (nativeDelayS > 0.05) {
        const double derr = std::fabs(conDelayS - nativeDelayS) / nativeDelayS;
        if (derr > worstDelayError) {
          worstDelayError = derr;
          worstDelaySong = entry.title;
        }
        if (derr > 0.25) {
          std::printf("  FAIL %s: convert delay %.2f s vs native %.2f s (%.0f%%)\n",
                      entry.title, conDelayS, nativeDelayS, 100.0 * derr);
          ++g_failures;
        }
      }
    }
  }
  std::printf("  audited %d songs with vibrato; worst convert rate error %.0f%% (%s), worst delay "
              "error %.0f%% (%s)\n", audited, 100.0 * worstRateError, worstRateSong.c_str(),
              100.0 * worstDelayError, worstDelaySong.c_str());
  if (g_failures == 0) std::printf("  all convert-mode renders match the native laws\n");
  std::printf("%s\n", g_failures == 0 ? "pass" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
