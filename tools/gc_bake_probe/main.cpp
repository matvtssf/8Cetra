// gc_bake_probe - GC import -> hub material -> bakeHubMaterialToAkaoBank -> decodeSpuAdpcm, compared SAMPLE BY
// SAMPLE with the hub's own decoded PCM. This is the measurement that tells the encoder, the bake's resampler and
// the import apart (docs/233): it prints one line per baked articulation, never an aggregate.
//   gc_bake_probe <set|rvz> <song-index> [--max-rate 32000]
#include "akseq/codec/gc/gc_audio_archive.h"
#include "akseq/codec/gc/gc_bake_to_psx.h"
#include "akseq/codec/gc/gc_import.h"
#include "akseq/codec/gc/gc_set.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/gc_engine.h"
#include "akseq/play/loop_alignment.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>

using namespace akseq;

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: gc_bake_probe <set|rvz> <song-index>\n");
    return 2;
  }
  std::error_code ec;
  auto set = std::filesystem::is_directory(argv[1], ec) ? codec::gc::buildSetFromDirectory(argv[1])
                                                         : codec::gc::buildSetFromDiscImageFile(argv[1], nullptr);
  if (!set.ok()) {
    std::fprintf(stderr, "set: %s\n", set.error.detail.c_str());
    return 3;
  }
  const std::size_t index = static_cast<std::size_t>(std::strtol(argv[2], nullptr, 10));
  auto imported = codec::gc::importGcSong(set.value, index);
  if (!imported.ok()) {
    std::fprintf(stderr, "import: %s\n", imported.error.detail.c_str());
    return 3;
  }
  play::GcNativeMaterial native;
  for (const auto& sample : imported.value.material.samples) {
    const auto pcm = codec::gc::decodeAdpcm4(sample.frames);
    if (!pcm.ok()) continue;
    play::GcNativeSample d;
    d.id = sample.id;
    d.pcm = pcm.value;
    d.looped = sample.loops && d.pcm.size() > 1;
    d.loopStart = std::min<std::size_t>(sample.loopStart, d.pcm.size() > 1 ? d.pcm.size() - 2 : 0);
    d.loopEnd = sample.loopEnd > d.loopStart ? std::min<std::size_t>(sample.loopEnd, d.pcm.size()) : d.pcm.size();
    d.sampleRate = sample.sampleRate;
    d.rootKey = sample.rootKey;
    native.samples.push_back(std::move(d));
  }
  std::map<std::string, const play::GcNativeSample*> byId;
  for (const auto& s : native.samples) byId[s.id] = &s;

  auto baked = codec::gc::bakeHubMaterialToAkaoBank(imported.value.score, native, {});
  if (!baked.ok()) {
    std::fprintf(stderr, "bake: %s\n", baked.error.detail.c_str());
    return 3;
  }
  const play::AkaoBank& bank = baked.value.bank;
  for (const auto& line : baked.value.report) std::printf("report: %s\n", line.c_str());
  std::printf("bank: %zu bytes, %zu articulations, %zu native samples\n", bank.samples.size(),
              bank.articulations.size(), native.samples.size());
  int bad = 0;
  for (std::size_t a = 0; a < bank.articulations.size(); ++a) {
    const auto& art = bank.articulations[a];
    const std::size_t off = static_cast<std::size_t>(art.spuStart - bank.spuDest);
    std::size_t end = off;
    while (end + 16 <= bank.samples.size()) {
      const bool last = (bank.samples[end + 1] & 1) != 0;
      end += 16;
      if (last) break;
    }
    const auto dec = play::decodeSpuAdpcm(std::span<const std::uint8_t>(bank.samples.data() + off, end - off));
    const std::string name = a < bank.articulationNames.size() ? bank.articulationNames[a] : std::string();
    const auto it = byId.find(name);
    if (it == byId.end()) {
      continue;
    }
    const play::GcNativeSample& src = *it->second;
    const double srcRate = src.sampleRate > 0 ? src.sampleRate : 32000.0;
    const double stored = art.storedRateHz;
    // Only a bake that kept the rate AND the length is comparable sample-for-sample.
    const bool sameRate = std::abs(stored - srcRate) < 0.5;
    const std::size_t n = std::min(dec.size(), src.pcm.size());
    double sig = 0, err = 0, maxd = 0;
    for (std::size_t i = 0; i < n; ++i) {
      const double s = src.pcm[i], e = s - dec[i];
      sig += s * s;
      err += e * e;
      maxd = std::max(maxd, std::abs(e));
    }
    const double snr = err > 0 ? 10.0 * std::log10((sig + 1e-9) / err) : 99.0;
    const bool flag = sameRate && snr < 20.0;
    if (flag) ++bad;
    std::printf("art %3zu %-34s src=%6zu@%5.0f dec=%6zu stored=%5.0f loop=%d snr=%5.1fdB maxd=%5.0f %s\n", a,
                name.c_str(), src.pcm.size(), srcRate, dec.size(), stored, art.spuLoop != art.spuStart ? 1 : 0,
                sameRate ? snr : -1.0, maxd, flag ? "<-- BAD" : (sameRate ? "" : "(resampled)"));
  }
  std::printf("flagged %d\n", bad);
  // (A) the encoder alone, per hub sample; (B) the bake's loop alignment per hub sample.
  int encBad = 0, alignBig = 0, alignRate = 0;
  double worst = 99;
  for (const auto& s : native.samples) {
    if (s.pcm.size() < 2) continue;
    std::vector<std::int16_t> pcm = s.pcm;
    std::int64_t ls = -1;
    const bool looped = s.looped && s.loopEnd > s.loopStart;
    if (looped) {
      pcm.resize(std::min(s.loopEnd, pcm.size()));
      ls = static_cast<std::int64_t>(std::min(s.loopStart, pcm.size() - 1));
    }
    const auto enc = play::encodeSpuAdpcm(pcm, ls);
    const auto dec = play::decodeSpuAdpcm(enc.blocks);
    const std::size_t n = std::min(dec.size(), pcm.size());
    double sig = 0, err = 0;
    for (std::size_t i = 0; i < n; ++i) {
      const double v = pcm[i], e = v - dec[i];
      sig += v * v;
      err += e * e;
    }
    const double snr = err > 0 ? 10.0 * std::log10((sig + 1e-9) / err) : 99.0;
    worst = std::min(worst, snr);
    if (snr < 20.0 && sig > 1e6) {
      ++encBad;
      std::printf("ENC  %-30s n=%zu snr=%.1f\n", s.id.c_str(), pcm.size(), snr);
    }
    if (looped) {
      play::HardwareLoopAlignOptions o;
      o.sourceRate = s.sampleRate > 0 ? static_cast<double>(s.sampleRate) : 32000.0;
      o.preferredRate = std::min(o.sourceRate, 16000.0);
      const auto al = play::alignLoopedPcmForHardwareBlock(pcm, static_cast<std::size_t>(ls), o);
      if (!al.pcm.empty() && al.pcm.size() > pcm.size() * 2) {
        ++alignBig;
        if (alignBig <= 8) {
          std::printf("ALIGN %-30s %zu -> %zu samples copies=%zu rate %.0f -> %.0f centsErr=%.1f\n", s.id.c_str(),
                      pcm.size(), al.pcm.size(), al.copies, o.sourceRate, al.encodedRateHz, al.pitchErrorCents);
        }
      }
      if (!al.pcm.empty() && std::abs(al.encodedRateHz - o.preferredRate) > 0.5) ++alignRate;
    }
  }
  std::printf("encoder: %d samples below 20 dB (worst %.1f dB); loop-align >2x growth: %d; rate changed: %d\n", encBad,
              worst, alignBig, alignRate);
  return 0;
}
