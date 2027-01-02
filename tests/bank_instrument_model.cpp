#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/genesis/sample_to_fm.h"
#include "akseq/config/instrument_model.h"
#include "akseq/hub/document.h"
#include "akseq/play/bank_instrument_model.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/hub_schedule.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
  if (condition) return;
  std::cerr << "FAIL: " << message << "\n";
  ++failures;
}

akseq::codec::akao::Event controlEvent(int opcode, int operand) {
  akseq::codec::akao::Event event;
  event.opcode = static_cast<std::uint8_t>(opcode);
  event.operandBytes = 1;
  event.raw[0] = static_cast<std::uint8_t>(operand);
  event.operand = operand;
  event.category = akseq::codec::akao::Category::Control;
  return event;
}

akseq::codec::akao::Event noteEvent(int key, int duration) {
  akseq::codec::akao::Event event;
  event.opcode = 0x80;
  event.category = akseq::codec::akao::Category::Note;
  event.key = key;
  event.duration = duration;
  return event;
}

akseq::play::AkaoBank sparseBank() {
  akseq::play::AkaoBank bank;
  for (int row = 0; row < 2; ++row) {
    akseq::play::AkaoArticulation articulation;
    articulation.unityKey = 60 + row;
    articulation.storedRateHz = 32000;
    bank.articulations.push_back(articulation);
    bank.sourcePcm.push_back({});
    bank.genesisPatches.push_back({});
    bank.articulationNames.push_back(row == 0 ? "zero" : "one");
    bank.articulationSources.push_back("sparse test");
  }
  bank.programMap.assign(33, -1);
  bank.programMap[0] = 0;
  bank.programMap[32] = 1;
  bank.programMapIsPerSong = true;
  return bank;
}

void testSparseProgramMapAlignment() {
  akseq::play::AkaoBank bank = sparseBank();
  akseq::config::InstrumentNames names;
  names.set(0, "zero");
  names.set(1, "one");
  akseq::config::InstrumentModel model =
      akseq::config::modelFromBank(bank.articulationCount(), names, 128, {}, &bank.articulationSources);

  akseq::play::alignModelInstrumentsToBank(bank, model);
  const akseq::config::Instrument* p32 = model.instrumentForProgram(32);
  check(p32 != nullptr && p32->samples.size() == 1 && p32->samples[0] == 1,
        "program 32 resolves to bank articulation 1 in the editable model");

  bank.genesisPatches[1].kind = akseq::config::GenesisVoiceKind::Fm;
  bank.genesisPatches[1].hasFm = true;
  bank.genesisPatches[1].fm.algorithm = 5;
  bank.genesisPatches[1].fm.feedback = 3;
  bank.genesisPatches[1].fm.operators[0].mul = 7;
  akseq::play::copyBankGenesisPatchesToModel(bank, model);
  const akseq::config::Instrument* fm = model.instrumentForProgram(32);
  check(fm != nullptr && fm->hasFm && fm->fmPatch.algorithm == 5 &&
            fm->fmPatch.feedback == 3 && fm->fmPatch.operators[0].mul == 7,
        "program 32 carries the exact FM patch committed to bank row 1");
  const akseq::config::Instrument* p0 = model.instrumentForProgram(0);
  check(p0 != nullptr && !p0->hasFm,
        "an unrelated program does not inherit the FM patch");

  bank.genesisPatches[1].kind = akseq::config::GenesisVoiceKind::Dac;
  bank.genesisPatches[1].hasFm = false;
  akseq::play::copyBankGenesisPatchesToModel(bank, model);
  const akseq::config::Instrument* dac = model.instrumentForProgram(32);
  check(dac != nullptr && !dac->hasFm && dac->fmPatch.algorithm == 0,
        "a DAC row clears the old FM claim in the model");
}

void testUsedSampleRows() {
  const akseq::play::AkaoBank bank = sparseBank();
  akseq::codec::akao::Sequence sequence;
  akseq::codec::akao::Track track;
  track.events.push_back(controlEvent(0xA1, 32));
  track.events.push_back(noteEvent(60, 10));
  track.events.push_back(controlEvent(0xA1, 0));
  track.events.push_back(noteEvent(67, 10));
  track.events.push_back(controlEvent(0xA1, 5));
  track.events.push_back(noteEvent(72, 10));
  sequence.tracks.push_back(std::move(track));

  const std::vector<int> programs = akseq::play::programsUsedInSequence(sequence);
  check(programs == std::vector<int>({0, 5, 32}),
        "used programs include the implicit/current program of every note");
  const std::vector<int> rows = akseq::play::usedSampleRowsInSong(bank, sequence);
  check(!rows.empty() && rows[0] == 0 && rows.back() == 1,
        "the song's used programs resolve through the bank's sparse program map");

  akseq::codec::akao::Sequence single;
  akseq::codec::akao::Track only;
  only.events.push_back(controlEvent(0xA1, 32));
  only.events.push_back(noteEvent(60, 10));
  single.tracks.push_back(std::move(only));
  const std::vector<int> one = akseq::play::usedSampleRowsInSong(bank, single);
  check(one == std::vector<int>({1}),
        "only the selected sparse row is marked when the song plays only that program");
}

void testAuditionBankIdentity() {
  akseq::codec::genesis::SampleToFmAuditionRequest pcmRequest;
  pcmRequest.kind = akseq::codec::genesis::SampleToFmAuditionRequest::Kind::Pcm;
  pcmRequest.pcm = {11, -22, 33, -44};
  pcmRequest.sampleRate = 32000;
  pcmRequest.key = 69;
  pcmRequest.looped = true;
  pcmRequest.loopStart = 1;
  pcmRequest.loopEnd = 3;
  const akseq::play::AkaoBank pcmBank =
      akseq::codec::genesis::makeSampleToFmAuditionBank(pcmRequest);
  check(pcmBank.articulationCount() == 1 && pcmBank.programMap.size() == 1 &&
            pcmBank.programMap[0] == 0,
        "PCM preview bank has one row and program 0 selects it");
  check(pcmBank.genesisPatches.size() == 1 &&
            pcmBank.genesisPatches[0].kind == akseq::config::GenesisVoiceKind::Dac &&
            !pcmBank.genesisPatches[0].hasFm,
        "PCM preview bank uses the Genesis DAC voice path");
  check(pcmBank.sourcePcm.size() == 1 && pcmBank.sourcePcm[0].pcm == pcmRequest.pcm &&
            pcmBank.sourcePcm[0].sampleRate == 32000 && pcmBank.sourcePcm[0].rootKey == 69 &&
            pcmBank.sourcePcm[0].looped && pcmBank.sourcePcm[0].loopStart == 1 &&
            pcmBank.sourcePcm[0].loopEnd == 3,
        "PCM preview carries the exact selected sample, rate, root and loop");

  akseq::codec::genesis::SampleToFmAuditionRequest fmRequest;
  fmRequest.kind = akseq::codec::genesis::SampleToFmAuditionRequest::Kind::FmPatch;
  fmRequest.key = 64;
  fmRequest.fmPatch.algorithm = 6;
  fmRequest.fmPatch.feedback = 4;
  fmRequest.fmPatch.operators[0].mul = 9;
  const akseq::play::AkaoBank fmBank =
      akseq::codec::genesis::makeSampleToFmAuditionBank(fmRequest);
  check(fmBank.articulationCount() == 1 && fmBank.genesisPatches.size() == 1 &&
            fmBank.genesisPatches[0].kind == akseq::config::GenesisVoiceKind::Fm &&
            fmBank.genesisPatches[0].hasFm &&
            fmBank.genesisPatches[0].fm.algorithm == 6 &&
            fmBank.genesisPatches[0].fm.feedback == 4 &&
            fmBank.genesisPatches[0].fm.operators[0].mul == 9,
        "FM preview bank carries the exact operator patch the editor shows");
}

void testAuditionBankRenders() {
  const auto renderPeak = [](const akseq::play::AkaoBank& bank) {
    akseq::codec::akao::Sequence sequence;
    akseq::codec::akao::Track track;
    track.events.push_back(controlEvent(0xA1, 0));
    track.events.push_back(noteEvent(60, 24));
    akseq::codec::akao::Event end;
    end.opcode = 0xFF;
    end.category = akseq::codec::akao::Category::End;
    end.tick = 24;
    track.events.push_back(end);
    track.endTick = 24;
    sequence.tracks.push_back(std::move(track));

    akseq::hub::DocumentProjectionOptions projectionOptions;
    projectionOptions.sourceDriver = "genesis";
    const auto projected = akseq::hub::projectDocument(sequence, &bank, projectionOptions);
    if (!projected.projected) return 0.0;
    const auto plan = akseq::play::scheduleFromHub(projected.score);
    akseq::play::GenesisRendererConfig config;
    config.sampleRate = 44100;
    config.oversample = 2;
    config.targetDriver = "genesis";
    akseq::play::GenesisRenderer renderer(config, bank);
    std::string error;
    if (!renderer.configureFromPlan(plan, &error)) return 0.0;
    std::vector<float> left(4096, 0.0f);
    std::vector<float> right(4096, 0.0f);
    renderer.render(left.data(), right.data(), left.size());
    double peak = 0.0;
    for (std::size_t i = 0; i < left.size(); ++i) {
      peak = std::max(peak, std::fabs(static_cast<double>(left[i])));
      peak = std::max(peak, std::fabs(static_cast<double>(right[i])));
    }
    return peak;
  };

  akseq::codec::genesis::SampleToFmAuditionRequest pcmRequest;
  pcmRequest.kind = akseq::codec::genesis::SampleToFmAuditionRequest::Kind::Pcm;
  pcmRequest.sampleRate = 44100;
  pcmRequest.key = 60;
  for (int i = 0; i < 2205; ++i) {
    pcmRequest.pcm.push_back(static_cast<std::int16_t>(
        std::lround(std::sin(2.0 * 3.14159265358979323846 * 261.625565 * i / 44100.0) * 24000.0)));
  }
  const akseq::play::AkaoBank pcmBank =
      akseq::codec::genesis::makeSampleToFmAuditionBank(pcmRequest);
  check(renderPeak(pcmBank) > 0.01,
        "the exact PCM audition bank is audible through GenesisRenderer");

  akseq::codec::genesis::SampleToFmAuditionRequest fmRequest;
  fmRequest.kind = akseq::codec::genesis::SampleToFmAuditionRequest::Kind::FmPatch;
  fmRequest.key = 60;
  fmRequest.fmPatch.algorithm = 4;
  fmRequest.fmPatch.feedback = 4;
  for (auto& op : fmRequest.fmPatch.operators) {
    op.mul = 1;
    op.totalLevel = 0;
    op.attackRate = 31;
    op.releaseRate = 12;
  }
  const akseq::play::AkaoBank fmBank =
      akseq::codec::genesis::makeSampleToFmAuditionBank(fmRequest);
  check(renderPeak(fmBank) > 0.001,
        "the exact FM patch audition bank is audible through GenesisRenderer");
}

void testBatchApply() {
  akseq::play::AkaoBank bank = sparseBank();
  akseq::codec::genesis::SampleToFmBatchEntry fm;
  fm.bankRow = 0;
  fm.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
  fm.fmPatch.algorithm = 5;
  fm.fmPatch.feedback = 2;
  akseq::codec::genesis::SampleToFmBatchEntry dac;
  dac.bankRow = 1;
  dac.mode = akseq::codec::genesis::SampleToFmMode::DacCopy;
  dac.dac.ok = true;
  dac.dac.destination = akseq::codec::genesis::SampleToFmDestination::Ym2612Dac;
  dac.dac.pcm = {100, -200, 300};
  dac.dac.sampleRate = 44100;
  dac.dac.rootKey = 64;
  const std::vector<akseq::codec::genesis::SampleToFmBatchEntry> entries{fm, dac};
  std::string error;
  check(akseq::codec::genesis::applySampleToFmBatchToBank(bank, entries, &error),
        "mixed FM + DAC batch applies to the bank");
  check(bank.genesisPatches.size() >= 2 &&
            bank.genesisPatches[0].kind == akseq::config::GenesisVoiceKind::Fm &&
            bank.genesisPatches[0].hasFm && bank.genesisPatches[0].fm.algorithm == 5,
        "batch FM row carries the selected patch");
  check(bank.genesisPatches.size() >= 2 &&
            bank.genesisPatches[1].kind == akseq::config::GenesisVoiceKind::Dac &&
            !bank.genesisPatches[1].hasFm && bank.sourcePcm.size() >= 2 &&
            bank.sourcePcm[1].pcm == dac.dac.pcm,
        "batch DAC row carries its exact converted PCM and voice kind");

  akseq::play::AkaoBank unchanged = bank;
  akseq::codec::genesis::SampleToFmBatchEntry invalid = fm;
  invalid.fmPatch.algorithm = 1;
  invalid.bankRow = 99;
  const std::vector<akseq::codec::genesis::SampleToFmBatchEntry> bad{fm, invalid};
  check(!akseq::codec::genesis::applySampleToFmBatchToBank(unchanged, bad, &error),
        "a batch with an out-of-range row is refused");
  check(unchanged.genesisPatches[0].fm.algorithm == 5 &&
            unchanged.sourcePcm[1].pcm == dac.dac.pcm,
        "a refused batch leaves the caller's bank untouched");
}

void testAuditionTuningAndSampleAdsr() {
  // 1. makeSampleToFmAuditionBank keeps rootKey separate from played key, plus fineTuneCents & ADSR.
  akseq::codec::genesis::SampleToFmAuditionRequest req;
  req.kind = akseq::codec::genesis::SampleToFmAuditionRequest::Kind::Pcm;
  req.sampleRate = 32000;
  req.key = 72;        // played note
  req.rootKey = 60;    // unity root key
  req.fineTuneCents = 25;
  req.looped = true;
  req.loopStart = 0;
  req.loopEnd = 1000;
  req.hasAdsr = true;
  // Fast attack (0), audible decay (dr=10), low sustain level (sl=2), hold sustain (sr=0x7F), release (8).
  req.adsrFields = {0, 10, 2, 0x7F, 8, 0, 0, 0};
  for (int i = 0; i < 1000; ++i) {
    req.pcm.push_back(static_cast<std::int16_t>(
        std::lround(std::sin(2.0 * 3.14159265358979323846 * 440.0 * i / 32000.0) * 24000.0)));
  }
  const akseq::play::AkaoBank bank = akseq::codec::genesis::makeSampleToFmAuditionBank(req);
  check(bank.articulations[0].unityKey == 60 && bank.articulations[0].fineTuneCents == 25 &&
            bank.articulations[0].adsrFields == req.adsrFields,
        "audition bank preserves separate rootKey, fineTuneCents and ADSR");
  check(bank.sourcePcm[0].rootKey == 60 && bank.sourcePcm[0].tuneCents == 25,
        "audition bank SourcePcm preserves rootKey and tuneCents");

  // 2. GenesisRenderer transposes PCM by note.pitch - rootKey + tuneCents/100 and decays looped PCM with ADSR.
  const auto renderBuf = [](const akseq::play::AkaoBank& b, int noteKey, int frames) {
    akseq::codec::akao::Sequence sequence;
    akseq::codec::akao::Track track;
    track.events.push_back(controlEvent(0xA1, 0));
    track.events.push_back(noteEvent(noteKey, 96));
    akseq::codec::akao::Event end;
    end.opcode = 0xFF;
    end.category = akseq::codec::akao::Category::End;
    end.tick = 96;
    track.events.push_back(end);
    track.endTick = 96;
    sequence.tracks.push_back(std::move(track));

    akseq::hub::DocumentProjectionOptions projectionOptions;
    projectionOptions.sourceDriver = "genesis";
    const auto projected = akseq::hub::projectDocument(sequence, &b, projectionOptions);
    const auto plan = akseq::play::scheduleFromHub(projected.score);
    akseq::play::GenesisRendererConfig cfg;
    cfg.sampleRate = 44100;
    cfg.oversample = 2;
    cfg.targetDriver = "genesis";
    akseq::play::GenesisRenderer renderer(cfg, b);
    std::string error;
    renderer.configureFromPlan(plan, &error);
    std::vector<float> left(static_cast<std::size_t>(frames), 0.0f);
    std::vector<float> right(static_cast<std::size_t>(frames), 0.0f);
    renderer.render(left.data(), right.data(), left.size());
    return left;
  };

  const auto rmsRange = [](const std::vector<float>& v, std::size_t start, std::size_t end) {
    double sum = 0.0;
    for (std::size_t i = start; i < end && i < v.size(); ++i) sum += static_cast<double>(v[i]) * v[i];
    return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1, std::min(end, v.size()) - start)));
  };

  const std::vector<float> decaying = renderBuf(bank, 60, 22050);
  const double earlyRms = rmsRange(decaying, 200, 1200);
  const double lateRms = rmsRange(decaying, 16000, 20000);
  check(earlyRms > 0.05 && lateRms < earlyRms * 0.45,
        "GenesisRenderer decays looped PCM when articulation carries a decaying ADSR");

  // 3. Positive fineTuneCents transposes upward compared to tuneCents == 0.
  auto zeroTuneReq = req;
  zeroTuneReq.fineTuneCents = 0;
  zeroTuneReq.hasAdsr = false;
  auto sharpReq = zeroTuneReq;
  sharpReq.fineTuneCents = 700;  // +7 semitones
  const auto countZeroCross = [](const std::vector<float>& v, std::size_t start, std::size_t len) {
    int zc = 0;
    for (std::size_t i = start + 1; i < start + len && i < v.size(); ++i) {
      if (v[i - 1] <= 0.0f && v[i] > 0.0f) ++zc;
    }
    return zc;
  };
  const int zcBase = countZeroCross(renderBuf(akseq::codec::genesis::makeSampleToFmAuditionBank(zeroTuneReq), 60, 8820), 1000, 6000);
  const int zcSharp = countZeroCross(renderBuf(akseq::codec::genesis::makeSampleToFmAuditionBank(sharpReq), 60, 8820), 1000, 6000);
  check(zcSharp > static_cast<int>(zcBase * 1.4),
        "GenesisRenderer applies SourcePcm::tuneCents to sample pitch step");
}

}  // namespace

int main() {
  testSparseProgramMapAlignment();
  testUsedSampleRows();
  testAuditionBankIdentity();
  testAuditionBankRenders();
  testBatchApply();
  testAuditionTuningAndSampleAdsr();
  if (failures == 0) {
    std::cout << "bank_instrument_model: all checks passed\n";
    return 0;
  }
  std::cerr << "bank_instrument_model: " << failures << " failure(s)\n";
  return 1;
}
