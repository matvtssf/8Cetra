// WAVEFORM-LEVEL gate for the hub -> AkaoBank bake (the bank the IT driver plays and the IT export decodes).
//
// The reported defect (Twilight Princess shop04, IT driver, four reports): the samples are distorted. Band
// averages and RMS ratios passed on corrupted audio four times, so this test compares SAMPLE BY SAMPLE: every
// baked wave is decoded back out of the bank bytes and diffed against the hub's own PCM.
//
// The fault it pins: a bank over the PSX ARAM budget was "compacted" to 16 kHz by `resamplePcm`, which has no
// anti-alias filter. The compaction was adopted whenever it was merely smaller, so a bank that could not fit
// anyway still had every wave decimated and aliased. A broken build fails the stored-rate check AND the
// per-sample SNR here.
#include "akseq/codec/gc/gc_bake_to_psx.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/gc_material.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* label) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", label);
  }
}

constexpr double kPi = 3.14159265358979323846;

// A bright, non-periodic-looking wave: two tones plus a 12 kHz partial. Content above 8 kHz is what a 16 kHz
// decimation without a low-pass folds back in.
std::vector<std::int16_t> makeWave(int index, std::size_t frames) {
  std::vector<std::int16_t> pcm(frames);
  const double f1 = 300.0 + 11.0 * index;
  for (std::size_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(i) / 32000.0;
    const double v = 6000.0 * std::sin(2.0 * kPi * f1 * t) + 3000.0 * std::sin(2.0 * kPi * 3100.0 * t) +
                     3000.0 * std::sin(2.0 * kPi * 12000.0 * t);
    pcm[i] = static_cast<std::int16_t>(std::lround(v));
  }
  return pcm;
}

}  // namespace

int main() {
  using namespace akseq;
  constexpr int kWaves = 170;  // 170 x 12000 frames: ~1.1 MB at 32 kHz AND ~570 KB at 16 kHz, so 16 kHz cannot fit 460 KiB either
  constexpr std::size_t kFrames = 12000;

  hub::HubScore score;
  score.timing.ticksPerQuarter = 48;
  score.timing.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
  score.timing.lengthTicks = 48;

  play::GcNativeMaterial material;
  hub::HubInstrument inst;
  inst.id = "gc:inst:0";
  inst.name = "Wide";
  inst.kind = hub::HubInstrument::Kind::Melodic;
  for (int i = 0; i < kWaves; ++i) {
    hub::HubSample s;
    s.id = "gc:smp:" + std::to_string(i);
    s.encoding = "pcm_s16";
    s.sampleRate = 32000;
    s.rootKey = 60;
    score.samples.push_back(s);
    play::GcNativeSample n;
    n.id = s.id;
    n.sampleRate = 32000;
    n.rootKey = 60;
    n.pcm = makeWave(i, kFrames);
    material.samples.push_back(std::move(n));
    inst.regions.push_back(hub::HubRegion{i, i, s.id, 1.0, 1.0, std::nullopt, std::nullopt});
  }
  score.instruments.push_back(inst);
  hub::HubTrack track;
  track.id = 0;
  track.voiceKind = "melodic";
  track.programs.push_back(hub::HubProgramChange{0, 0, "gc:inst:0"});
  for (int i = 0; i < kWaves; ++i) track.notes.push_back(hub::HubNote{i * 2, 2, static_cast<double>(i), 1.0, false});
  track.endTick = 200;
  score.tracks.push_back(track);

  const auto baked = codec::gc::bakeHubMaterialToAkaoBank(score, material);
  check(baked.ok(), "the bake succeeds");
  if (!baked.ok()) return 1;
  const play::AkaoBank& bank = baked.value.bank;
  check(bank.articulations.size() == static_cast<std::size_t>(kWaves), "one articulation per hub sample");

  int worstIndex = -1;
  double worstSnr = 1e9;
  int rateChanged = 0;
  int lengthChanged = 0;
  for (std::size_t a = 0; a < bank.articulations.size() && a < static_cast<std::size_t>(kWaves); ++a) {
    const auto& art = bank.articulations[a];
    if (art.storedRateHz != 32000u) ++rateChanged;
    const std::size_t off = static_cast<std::size_t>(art.spuStart - bank.spuDest);
    std::size_t end = off;
    while (end + 16 <= bank.samples.size()) {
      const bool last = (bank.samples[end + 1] & 1) != 0;
      end += 16;
      if (last) break;
    }
    const auto dec = play::decodeSpuAdpcm(std::span<const std::uint8_t>(bank.samples.data() + off, end - off));
    const auto& src = material.samples[a].pcm;
    if (dec.size() < src.size() || dec.size() > src.size() + 28) ++lengthChanged;
    const std::size_t n = std::min(dec.size(), src.size());
    double sig = 0.0, err = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
      const double s = src[i], e = s - dec[i];
      sig += s * s;
      err += e * e;
    }
    const double snr = err > 0.0 ? 10.0 * std::log10(sig / err) : 99.0;
    if (snr < worstSnr) {
      worstSnr = snr;
      worstIndex = static_cast<int>(a);
    }
  }
  std::printf("worst per-wave SNR %.1f dB (wave %d); %d rate-changed, %d length-changed\n", worstSnr, worstIndex,
              rateChanged, lengthChanged);
  check(rateChanged == 0, "every baked wave keeps the hub's 32 kHz rate (no 16 kHz decimation)");
  check(lengthChanged == 0, "every baked wave keeps the hub's frame count (to one block of padding)");
  check(worstSnr > 18.0, "every baked wave decodes within ADPCM noise of the hub PCM, sample by sample");

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
