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
#include "akseq/codec/it/it_import.h"
#include "akseq/codec/it/it_module.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/gc_material.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/software_mixer_renderer.h"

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

  // 2. SoftwareMixerRenderer with hub native GC material (multi-region melodic + drum kit):
  //    every note resolves directly to its native sample, renders cleanly with zero clicks/repairs.
  {
    hub::HubScore mixScore;
    mixScore.timing.ticksPerQuarter = 48;
    mixScore.timing.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    mixScore.timing.lengthTicks = 192;

    play::GcNativeMaterial natMat;
    auto addTone = [&](const std::string& id, double freqHz) {
      hub::HubSample hs;
      hs.id = id;
      hs.encoding = "pcm_s16";
      hs.sampleRate = 32000;
      hs.rootKey = 60;
      mixScore.samples.push_back(hs);

      play::GcNativeSample ns;
      ns.id = id;
      ns.sampleRate = 32000;
      ns.rootKey = 60;
      ns.pcm.resize(16000);
      for (std::size_t i = 0; i < ns.pcm.size(); ++i) {
        ns.pcm[i] = static_cast<std::int16_t>(
            std::lround(12000.0 * std::sin(2.0 * kPi * freqHz * static_cast<double>(i) / 32000.0)));
      }
      natMat.samples.push_back(std::move(ns));
    };
    addTone("gc:11:toneA", 440.0);
    addTone("gc:11:toneB", 880.0);
    addTone("gc:11:drumA", 220.0);

    hub::HubInstrument melInst;
    melInst.id = "gc:11:program0";
    melInst.kind = hub::HubInstrument::Kind::Melodic;
    melInst.regions.push_back(hub::HubRegion{0, 59, "gc:11:toneA", 1.0, 1.0, std::nullopt, std::nullopt});
    melInst.regions.push_back(hub::HubRegion{60, 127, "gc:11:toneB", 1.0, 1.0, std::nullopt, std::nullopt});
    mixScore.instruments.push_back(melInst);

    hub::HubInstrument drumInst;
    drumInst.id = "gc:11:program1";
    drumInst.kind = hub::HubInstrument::Kind::Drum;
    drumInst.regions.push_back(hub::HubRegion{36, 36, "gc:11:drumA", 1.0, 1.0, std::nullopt, std::nullopt});
    mixScore.instruments.push_back(drumInst);

    hub::HubTrack t0;
    t0.id = 0;
    t0.voiceKind = "melodic";
    t0.programs.push_back(hub::HubProgramChange{0, 0, "gc:11:program0"});
    t0.notes.push_back(hub::HubNote{0, 48, 48.0, 1.0, false});
    t0.notes.push_back(hub::HubNote{48, 48, 72.0, 1.0, false});
    t0.endTick = 192;
    mixScore.tracks.push_back(t0);

    hub::HubTrack t1;
    t1.id = 1;
    t1.voiceKind = "percussion";
    t1.programs.push_back(hub::HubProgramChange{0, 1, "gc:11:program1"});
    t1.notes.push_back(hub::HubNote{0, 24, 36.0, 1.0, false});
    t1.endTick = 192;
    mixScore.tracks.push_back(t1);

    const play::HubSchedule plan = play::scheduleFromHub(mixScore);
    play::SoftwareMixerConfig cfg;
    cfg.sampleRate = 44100;
    cfg.targetDriver = "it";
    cfg.nativeMaterial = std::make_shared<play::GcNativeMaterial>(natMat);
    play::AkaoBank emptyBank;
    play::SoftwareMixerRenderer renderer(cfg, emptyBank);
    std::string err;
    const bool ok = renderer.configureFromPlan(plan, &err);
    check(ok, "SoftwareMixerRenderer configures from native GC material");
    check(renderer.nativeSamples() == 3, "SoftwareMixerRenderer reports 3 native samples");
    check(renderer.plannedNotes() == 3 && renderer.plannedNotesWithSample() == 3,
          "SoftwareMixerRenderer resolves all 3 multi-region + drum notes");

    std::vector<float> left(22050, 0.0f);
    std::vector<float> right(22050, 0.0f);
    renderer.render(left.data(), right.data(), left.size());
    double rms = 0.0;
    double maxStep = 0.0;
    for (std::size_t i = 0; i < left.size(); ++i) {
      rms += static_cast<double>(left[i]) * static_cast<double>(left[i]);
      if (i > 0) maxStep = std::max(maxStep, std::abs(static_cast<double>(left[i] - left[i - 1])));
    }
    rms = std::sqrt(rms / static_cast<double>(left.size()));
    check(rms > 0.02 && maxStep < 0.25, "SoftwareMixerRenderer native GC playback is non-silent and click-free");
    check(renderer.dropoutRepairsForCheck() == 0, "native GC playback runs 0 dropout repairs");
  }

  // 3. SoftwareMixerRenderer non-native bank path (`targetDriver = "it"`):
  //    a pure 1 kHz sine wave must NOT have its zero-crossings chopped by `repairCut`.
  {
    std::vector<std::int16_t> sine(44100);
    for (std::size_t i = 0; i < sine.size(); ++i) {
      sine[i] = static_cast<std::int16_t>(
          std::lround(16384.0 * std::sin(2.0 * kPi * 1000.0 * static_cast<double>(i) / 44100.0)));
    }
    const play::AdpcmStream encoded = play::encodeSpuAdpcm(sine, 0);
    play::AkaoBank sineBank;
    sineBank.spuDest = 0x1010;
    sineBank.samples = encoded.blocks;
    sineBank.sampleSize = static_cast<std::uint32_t>(sineBank.samples.size());
    play::AkaoArticulation art;
    art.spuStart = 0x1010;
    art.spuLoop = 0x1010;
    art.unityKey = 60;
    art.storedRateHz = 44100;
    art.adsrFields = {1, 15, 15, 127, 0, 4, 0, 4};
    art.adsr = play::adsrFromFields(art.adsrFields.data());
    sineBank.articulations.push_back(art);
    sineBank.programMap = {0};

    hub::HubScore sineScore;
    sineScore.timing.ticksPerQuarter = 48;
    sineScore.timing.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    sineScore.timing.lengthTicks = 96;
    hub::HubSample hs;
    hs.id = "psx:smp:0";
    hs.sampleRate = 44100;
    hs.rootKey = 60;
    sineScore.samples.push_back(hs);
    hub::HubInstrument hi;
    hi.id = "psx:inst:0";
    hi.regions.push_back(hub::HubRegion{0, 127, "psx:smp:0", 1.0, 1.0, std::nullopt, std::nullopt});
    sineScore.instruments.push_back(hi);
    hub::HubTrack ht;
    ht.id = 0;
    ht.voiceKind = "melodic";
    ht.programs.push_back(hub::HubProgramChange{0, 0, "psx:inst:0"});
    ht.notes.push_back(hub::HubNote{0, 96, 60.0, 1.0, false});
    ht.endTick = 96;
    sineScore.tracks.push_back(ht);

    const play::HubSchedule plan = play::scheduleFromHub(sineScore);
    play::SoftwareMixerConfig cfg;
    cfg.sampleRate = 44100;
    cfg.targetDriver = "it";
    play::SoftwareMixerRenderer renderer(cfg, sineBank);
    std::string err;
    check(renderer.configureFromPlan(plan, &err), "SoftwareMixerRenderer configures non-native ADPCM sine");
    std::vector<float> left(22050, 0.0f);
    std::vector<float> right(22050, 0.0f);
    renderer.render(left.data(), right.data(), left.size());
    check(renderer.dropoutRepairsForCheck() == 0,
          "non-native 1 kHz sine triggers 0 false dropout repairs on zero-crossings");
    double sumSin = 0.0, sumCos = 0.0, sig2 = 0.0;
    constexpr std::size_t kStart = 1024;
    constexpr std::size_t kEnd = 16384;
    for (std::size_t i = kStart; i < kEnd; ++i) {
      const double phase = 2.0 * kPi * 1000.0 * static_cast<double>(i) / 44100.0;
      const double y = static_cast<double>(left[i]);
      sumSin += y * std::sin(phase);
      sumCos += y * std::cos(phase);
      sig2 += y * y;
    }
    const double n = static_cast<double>(kEnd - kStart);
    const double tonePower = 2.0 * (sumSin * sumSin + sumCos * sumCos) / (n * n);
    const double totalPower = sig2 / n;
    const double thdRatio = totalPower > 0.0 ? tonePower / totalPower : 0.0;
    std::printf("non-native 1 kHz sine purity: %.4f (repairs=%zu)\n", thdRatio,
                renderer.dropoutRepairsForCheck());
    check(thdRatio > 0.95, "non-native 1 kHz sine keeps >95% fundamental purity (no zero-crossing chopping)");
  }

  // 4. `pcmOnlyForUsedPrograms` fast path: skips unused palette programs, preserves exact hub PCM,
  //    loop points, `rootKey = baseUnity`, `sampleRate = lround(srcRate * pitchRatio)`, and C5Speed pitch.
  {
    hub::HubScore fastScore;
    fastScore.timing.ticksPerQuarter = 48;
    fastScore.timing.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    fastScore.timing.lengthTicks = 96;

    play::GcNativeMaterial fastMat;
    auto addSample = [&](const std::string& id, std::uint32_t rate, int rootKey, bool looped,
                         std::size_t loopStart, std::size_t loopEnd, double freqHz) {
      hub::HubSample hs;
      hs.id = id;
      hs.encoding = "pcm_s16";
      hs.sampleRate = rate;
      hs.rootKey = rootKey;
      fastScore.samples.push_back(hs);

      play::GcNativeSample ns;
      ns.id = id;
      ns.sampleRate = rate;
      ns.rootKey = rootKey;
      ns.looped = looped;
      ns.loopStart = loopStart;
      ns.loopEnd = loopEnd;
      ns.pcm.resize(1200);
      for (std::size_t i = 0; i < ns.pcm.size(); ++i) {
        ns.pcm[i] = static_cast<std::int16_t>(
            std::lround(14000.0 * std::sin(2.0 * kPi * freqHz * static_cast<double>(i) / rate)));
      }
      fastMat.samples.push_back(std::move(ns));
    };
    addSample("gc:11:mel", 32000, 60, true, 100, 1000, 440.0);
    addSample("gc:11:drum", 22050, 60, false, 0, 0, 180.0);
    addSample("gc:11:unused", 44100, 60, false, 0, 0, 660.0);

    hub::HubInstrument inst0;
    inst0.id = "gc:11:program0";
    inst0.kind = hub::HubInstrument::Kind::Melodic;
    inst0.regions.push_back(hub::HubRegion{0, 127, "gc:11:mel", 1.0, 1.5, std::nullopt, std::nullopt});
    fastScore.instruments.push_back(inst0);

    hub::HubInstrument inst1;
    inst1.id = "gc:11:program1";
    inst1.kind = hub::HubInstrument::Kind::Drum;
    inst1.regions.push_back(hub::HubRegion{36, 36, "gc:11:drum", 1.0, 1.0, std::nullopt, std::nullopt});
    fastScore.instruments.push_back(inst1);

    hub::HubInstrument inst2;
    inst2.id = "gc:11:program2";
    inst2.kind = hub::HubInstrument::Kind::Melodic;
    inst2.regions.push_back(hub::HubRegion{0, 127, "gc:11:unused", 1.0, 1.0, std::nullopt, std::nullopt});
    fastScore.instruments.push_back(inst2);

    hub::HubTrack ht0;
    ht0.id = 0;
    ht0.voiceKind = "melodic";
    ht0.programs.push_back(hub::HubProgramChange{0, 0, "gc:11:program0"});
    ht0.notes.push_back(hub::HubNote{0, 48, 60.0, 1.0, false});
    ht0.endTick = 96;
    fastScore.tracks.push_back(ht0);

    hub::HubTrack ht1;
    ht1.id = 1;
    ht1.voiceKind = "percussion";
    ht1.programs.push_back(hub::HubProgramChange{0, 1, "gc:11:program1"});
    ht1.notes.push_back(hub::HubNote{0, 24, 36.0, 1.0, false});
    ht1.endTick = 96;
    fastScore.tracks.push_back(ht1);

    codec::gc::GcPsxBakeOptions fastOpts;
    fastOpts.pcmOnlyForUsedPrograms = true;
    const auto fastBaked = codec::gc::bakeHubMaterialToAkaoBank(fastScore, fastMat, {}, fastOpts);
    check(fastBaked.ok(), "pcmOnlyForUsedPrograms bake succeeds");
    if (fastBaked.ok()) {
      const play::AkaoBank& fb = fastBaked.value.bank;
      check(fb.articulations.size() == 2, "pcmOnlyForUsedPrograms skips unused palette program (2 of 3 baked)");
      check(fb.sourcePcm.size() == 2, "pcmOnlyForUsedPrograms populates sourcePcm for every articulation");
      if (fb.sourcePcm.size() == 2 && fb.articulations.size() == 2) {
        const auto& sp0 = fb.sourcePcm[0];
        const auto& nat0 = fastMat.samples[0];
        bool exactPcm = (sp0.pcm.size() == 1000);
        for (std::size_t i = 0; exactPcm && i < sp0.pcm.size(); ++i) {
          if (sp0.pcm[i] != nat0.pcm[i]) exactPcm = false;
        }
        check(exactPcm, "sourcePcm[0] carries bit-exact hub PCM up to loopEnd");
        check(sp0.looped && sp0.loopStart == 100 && sp0.loopEnd == 1000,
              "sourcePcm[0] preserves exact sample-domain loop points");
        check(sp0.rootKey == 60 && sp0.sampleRate == 48000u,
              "sourcePcm[0] preserves rootKey=60 and effRate=48000 (32000 * 1.5)");
        const std::uint32_t c5 = codec::it::c5SpeedForUnity(fb.articulations[0].unityKey,
                                                             fb.articulations[0].fineTuneCents);
        const double expectedC5 = 48000.0 * std::pow(2.0, (72.0 - 60.0) / 12.0);
        check(std::abs(static_cast<double>(c5) - expectedC5) / expectedC5 < 0.01,
              "c5SpeedForUnity(art0) matches effRate * 2^((72 - baseUnity)/12)");
        check(fb.articulations[1].drumUnityKey == 60,
              "pcmOnlyForUsedPrograms preserves drumUnityKey=baseUnity (60)");
      }
    }
  }

  // 5. 1-node sustain hold (`sustainBegin == sustainEnd == 0` on `[(0, 64), (1, 0)]`):
  //    importing an IT instrument with a 1-node sustain envelope must hold at 64 while the key is down,
  //    NOT step into node 1 and silence the note on tick 1.
  {
    codec::it::Module mod;
    mod.header.songName = "SustainHoldTest";
    mod.header.initialSpeed = 6;
    mod.header.initialTempo = 120;
    mod.header.globalVolume = 128;
    mod.header.mixVolume = 48;
    mod.header.useInstruments = true;
    mod.header.linearSlides = true;
    mod.header.channelPan.fill(32);
    mod.header.channelVolume.fill(64);
    mod.orders = {0};

    codec::it::Sample smp;
    smp.present = true;
    smp.sixteenBit = true;
    smp.convert = 1;
    smp.c5Speed = 8363;
    smp.globalVolume = 64;
    smp.volume = 64;
    smp.pcm.assign(2000, 16000);
    smp.lengthFrames = static_cast<std::uint32_t>(smp.pcm.size());
    mod.samples.push_back(std::move(smp));

    codec::it::Instrument ins;
    ins.present = true;
    ins.globalVolume = 128;
    ins.defaultPan = 128;
    ins.fadeOut = 128;
    for (int k = 0; k < 120; ++k) {
      ins.keyboardNote[static_cast<std::size_t>(k)] = k;
      ins.keyboardSample[static_cast<std::size_t>(k)] = 1;
    }
    ins.volumeEnvelope.enabled = true;
    ins.volumeEnvelope.sustainEnabled = true;
    ins.volumeEnvelope.sustainBegin = 0;
    ins.volumeEnvelope.sustainEnd = 0;
    ins.volumeEnvelope.pointCount = 2;
    ins.volumeEnvelope.points[0] = {0, 64};
    ins.volumeEnvelope.points[1] = {1, 0};
    mod.instruments.push_back(std::move(ins));

    codec::it::Pattern pat;
    pat.rows = 20;
    pat.rowsData.resize(20);
    for (auto& r : pat.rowsData) r.cells.resize(1);
    pat.rowsData[0].cells[0].note = 48;
    pat.rowsData[0].cells[0].instrument = 1;
    pat.rowsData[16].cells[0].note = codec::it::kNoteOff;
    mod.patterns.push_back(std::move(pat));

    const auto imported = codec::it::importIt(mod);
    check(imported.ok(), "importIt succeeds on 1-node sustain envelope module");
    if (imported.ok() && !imported.value.sequence.tracks.empty()) {
      int minVolumeDuringHold = 127;
      for (const auto& ev : imported.value.sequence.tracks[0].events) {
        if (ev.opcode == 0xA3 && ev.tick >= 1 && ev.tick < 96) {
          minVolumeDuringHold = std::min(minVolumeDuringHold, static_cast<int>(ev.operand & 0x7F));
        }
      }
      check(minVolumeDuringHold >= 100,
            "1-node sustain envelope holds full level while note is down (does not silence at tick 1)");
    }
  }

  // 6. Drum sample default panning propagation (`HubRegion::pan` -> `AkaoArticulation::percussionPan`):
  //    two drum keys sharing one wave with different pans get distinct articulations carrying their pans.
  {
    hub::HubScore panScore;
    panScore.timing.ticksPerQuarter = 48;
    panScore.timing.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    panScore.timing.lengthTicks = 96;

    play::GcNativeMaterial panMat;
    hub::HubSample hs{"gc:11:shared_drum", "shared", "pcm_s16", 32000, 60, 0, {}};
    panScore.samples.push_back(hs);
    play::GcNativeSample ns;
    ns.id = "gc:11:shared_drum";
    ns.sampleRate = 32000;
    ns.rootKey = 60;
    ns.pcm.assign(400, 8000);
    panMat.samples.push_back(ns);

    hub::HubInstrument kit;
    kit.id = "gc:11:program0";
    kit.kind = hub::HubInstrument::Kind::Drum;
    kit.regions.push_back(hub::HubRegion{36, 36, "gc:11:shared_drum", 1.0, 1.0, -0.75, std::nullopt});
    kit.regions.push_back(hub::HubRegion{38, 38, "gc:11:shared_drum", 1.0, 1.0, 0.75, std::nullopt});
    panScore.instruments.push_back(kit);

    hub::HubTrack ht;
    ht.id = 0;
    ht.voiceKind = "percussion";
    ht.programs.push_back(hub::HubProgramChange{0, 0, "gc:11:program0"});
    ht.notes.push_back(hub::HubNote{0, 24, 36.0, 1.0, false});
    ht.notes.push_back(hub::HubNote{24, 24, 38.0, 1.0, false});
    ht.endTick = 96;
    panScore.tracks.push_back(ht);

    for (bool fastMode : {true, false}) {
      codec::gc::GcPsxBakeOptions opts;
      opts.pcmOnlyForUsedPrograms = fastMode;
      const auto panBaked = codec::gc::bakeHubMaterialToAkaoBank(panScore, panMat, {}, opts);
      check(panBaked.ok(), "drum pan bake succeeds");
      if (panBaked.ok()) {
        const auto& arts = panBaked.value.bank.articulations;
        check(arts.size() == 2, "two drum keys with different pans split cache into 2 articulations");
        if (arts.size() == 2) {
          check(arts[0].percussionPan == 16 && arts[1].percussionPan == 111,
                "percussionPan preserves left (16) and right (111) pan from HubRegion::pan");
        }
      }
    }
  }

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
