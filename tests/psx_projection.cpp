// Tests for the PSX -> hub projection (docs/156 increment 4, docs/189 P2).
//
// The adapter's contract: tempo/meter/loop and every note's tick, pitch and AUDIBLE length (ties included)
// reach the hub; the track voice kind survives; the bank becomes instrument/sample identities; the AKAO
// program timeline (0xA1) becomes the hub's schema-v1 program assignment; and everything it does not project
// is named in the report. The projection must also serialise through the hub schema.

#include "akseq/hub/psx_projection.h"
#include "akseq/hub/psx_realize.h"

#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/sdsp_engine.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/software_mixer_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// The importer's own period law, reproduced in the test so the tempo expectation is independent of the
// projection's inverse (they must meet at 120 bpm).
std::uint16_t periodForBpm(double bpm, std::int32_t ppqn) {
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  const double period = (bpm * ppqn * 65536.0 * (kFreqV1 / kClockPer8)) / 60.0;
  return static_cast<std::uint16_t>(std::lround(period));
}

akseq::codec::akao::Event makeEvent(std::uint8_t opcode, akseq::codec::akao::Category category,
                                    std::int32_t tick) {
  akseq::codec::akao::Event event;
  event.opcode = opcode;
  event.category = category;
  event.tick = tick;
  return event;
}

akseq::codec::akao::Sequence makeSequence() {
  using akseq::codec::akao::Category;
  using akseq::codec::akao::Event;
  using akseq::codec::akao::Sequence;
  using akseq::codec::akao::Track;

  Sequence sequence;
  sequence.ppqn = 48;
  Track lead;
  lead.endTick = 96;
  {
    Event tempo = makeEvent(0xE8, Category::Tempo, 0);
    tempo.operandBytes = 2;
    const std::uint16_t period = periodForBpm(120.0, 48);
    tempo.raw = {static_cast<std::uint8_t>(period & 0xFF),
                 static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
    tempo.operand = period;
    lead.events.push_back(tempo);

    Event meter = makeEvent(0xFD, Category::Meter, 0);
    meter.operandBytes = 2;
    meter.raw = {48, 4, 0};
    lead.events.push_back(meter);

    // THE PROGRAM TIMELINE (schema v1, docs/189 P2): two 0xA1 changes, one at tick 0 and one at tick 48. The
    // instrument ids name the projection's own articulation namespace ("psx:art:N"), which is also how the
    // bank becomes HubInstrument ids below.
    Event program0 = makeEvent(0xA1, Category::Control, 0);
    program0.operandBytes = 1;
    program0.raw = {0, 0, 0};
    program0.operand = 0;
    lead.events.push_back(program0);
    Event program1 = makeEvent(0xA1, Category::Control, 48);
    program1.operandBytes = 1;
    program1.raw = {1, 0, 0};
    program1.operand = 1;
    lead.events.push_back(program1);

    lead.events.push_back(makeEvent(0xC8, Category::Loop, 0));  // loop start

    Event note1 = makeEvent(0x00, Category::Note, 0);
    note1.key = 60;
    note1.duration = 10;
    note1.deltaTime = 12;
    lead.events.push_back(note1);

    Event tie = makeEvent(0x86, Category::Tie, 10);
    tie.duration = 5;
    tie.deltaTime = 5;  // the tie's deltaTime is what audibleTicksOfNote extends by
    lead.events.push_back(tie);

    Event note2 = makeEvent(0x00, Category::Note, 24);
    note2.key = 67;
    note2.duration = 8;
    note2.deltaTime = 10;
    lead.events.push_back(note2);

    Event loopUntil = makeEvent(0xC9, Category::Loop, 96);
    loopUntil.operandBytes = 1;
    loopUntil.raw = {2, 0, 0};
    loopUntil.operand = 2;
    lead.events.push_back(loopUntil);
  }
  Track drums;
  drums.endTick = 48;
  drums.voiceKind = akseq::codec::akao::VoiceKind::Percussion;
  {
    Event hit = makeEvent(0x00, Category::Note, 0);
    hit.key = 36;
    hit.duration = 5;
    hit.deltaTime = 6;
    drums.events.push_back(hit);
  }
  sequence.tracks = {lead, drums};
  sequence.noteCount = 3;
  return sequence;
}

akseq::play::AkaoBank makeBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.samples = std::vector<std::uint8_t>(64, 0);
  akseq::play::AkaoArticulation piano;
  piano.unityKey = 60;
  piano.fineTuneCents = -5;
  piano.spuStart = 0x1000;
  piano.spuLoop = 0x1200;
  akseq::play::AkaoArticulation kick;
  kick.unityKey = 36;
  kick.drumUnityKey = 36;
  kick.percussionIndex = 0;
  kick.percussionPan = 32;
  kick.spuStart = 0x1000;
  kick.spuLoop = 0x1010;
  bank.articulations = {piano, kick};
  bank.articulationNames = {"piano", "kick"};
  return bank;
}

}  // namespace

int main() {
  using namespace akseq::hub;
  using akseq::codec::akao::Sequence;

  std::printf("== psx projection: timing, notes, loop, voice kind ==\n");
  const Sequence sequence = makeSequence();
  const akseq::play::AkaoBank bank = makeBank();
  PsxProjectionOptions options;
  options.sourceDriver = "ff7";
  options.sourceName = "fixture song";
  const PsxProjectionResult projection = projectPsxSequence(sequence, &bank, options);
  const HubScore& score = projection.score;

  check(score.timing.ticksPerQuarter == 48, "timing: 48 ticks per quarter is carried");
  check(score.timing.tempoMap.size() == 1 && std::abs(score.timing.tempoMap[0].bpm - 120.0) < 1.0,
        "timing: the E8 period reads back as ~120 bpm");
  check(score.timing.meterMap.size() == 1 && score.timing.meterMap[0].numerator == 4 &&
            score.timing.meterMap[0].denominator == 4,
        "timing: 0xFD {48,4} becomes 4/4");
  check(score.timing.lengthTicks >= 96, "timing: the song length covers the loop end tick");
  check(score.timing.loop.kind == HubLoopKind::Counted && score.timing.loop.executions == 2 &&
            score.timing.loop.startTick == 0 && score.timing.loop.endTick == 96,
        "timing: the counted loop keeps its start/end/count");

  check(score.tracks.size() == 2, "tracks: both model tracks are projected");
  const HubTrack& lead = score.tracks[0];
  check(lead.voiceKind == "melodic", "tracks: the lead track is melodic");
  check(lead.notes.size() == 2, "notes: two notes, not one per tie");
  check(std::abs(lead.notes[0].pitch - 60.0) < 1e-9, "notes: the first key is carried as pitch 60");
  const std::int32_t expectedFirst =
      akseq::codec::akao::audibleTicksOfNote(sequence.tracks[0], 5);  // index of the first Note event
  check(lead.notes[0].durationTicks == expectedFirst,
        "notes: the first note carries the model's audible length (expected " +
            std::to_string(expectedFirst) + ", got " + std::to_string(lead.notes[0].durationTicks) + ")");
  check(expectedFirst > static_cast<std::int32_t>(sequence.tracks[0].events[5].duration),
        "notes: the following tie extends the first note's audible length");
  check(lead.notes[1].pitch == 67.0, "notes: the second key is carried");
  check(lead.notes[0].velocity == 1.0, "notes: velocity is the stated hub default, not a fabricated value");
  check(score.tracks[1].voiceKind == "percussion", "tracks: the percussion voice kind survives");

  std::printf("== psx projection: program timeline (schema v1, docs/189 P2) ==\n");
  check(lead.programs.size() == 2, "programs: both 0xA1 events reach the hub");
  check(lead.programs[0].tick == 0 && lead.programs[0].program == 0 &&
            lead.programs[0].instrumentId == "psx:art:0",
        "programs: the first change keeps tick, program and the namespaced instrument id");
  check(lead.programs[1].tick == 48 && lead.programs[1].program == 1 &&
            lead.programs[1].instrumentId == "psx:art:1",
        "programs: the second change keeps its tick and program");
  check(score.tracks[1].programs.empty(), "programs: a track with no 0xA1 event gets no invented assignment");

  std::printf("== psx projection: bank identities ==\n");
  check(score.instruments.size() == 2, "bank: one instrument per articulation");
  check(score.instruments[0].id == "psx:art:0" && score.instruments[0].name == "piano",
        "bank: namespaced id and the bank's own name");
  check(score.instruments[1].kind == HubInstrument::Kind::Drum &&
            score.instruments[1].drumRecords.size() == 1 &&
            score.instruments[1].drumRecords[0].key == 36,
        "bank: a percussion row becomes a drum record at its key");
  check(score.samples.size() == 2 && score.samples[0].encoding == "psx_adpcm" &&
            score.samples[0].rootKey == 60 && score.samples[0].tuneCents == -5,
        "bank: each articulation has a PSX ADPCM sample with its unity key and fine tune");
  check(score.instruments[0].regions.size() == 1 &&
            score.instruments[0].regions[0].sample == score.samples[0].id,
        "bank: the region points at the namespaced sample id");

  std::printf("== psx projection: named losses and schema round-trip ==\n");
  std::string reportText;
  for (const std::string& line : projection.report) reportText += line + "\n";
  check(reportText.find("NOT projected") != std::string::npos,
        "report: the not-projected ledger line is present");
  check(reportText.find("no per-note velocity") != std::string::npos,
        "report: the missing per-note velocity is stated");
  check(reportText.find("loop end equals its start") != std::string::npos,
        "report: the undecoded sample extents are stated");
  check(reportText.find("tie(s) are folded") != std::string::npos,
        "report: the tie fold is stated");
  check(reportText.find("2 program change(s)") != std::string::npos,
        "report: the program-change count is stated");

  std::string error;
  const auto json = hubScoreToJson(score, &error);
  check(json.has_value(), "schema: the projection serialises: " + error);
  if (json.has_value()) {
    const auto decoded = hubScoreFromJson(*json, &error);
    check(decoded.has_value(), "schema: the projection parses back: " + error);
    if (decoded.has_value()) {
      const auto again = hubScoreToJson(*decoded, &error);
      check(again.has_value() && *again == *json, "schema: re-encoding the projection is byte-identical");
    }
  }

  std::printf("== psx projection: the tracker filter lane ==\n");
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Track;
    Sequence filterSequence;
    filterSequence.ppqn = 48;
    Track track;
    track.endTick = 48;
    Event tempo = makeEvent(0xE8, Category::Tempo, 0);
    tempo.operandBytes = 2;
    const std::uint16_t period = periodForBpm(120.0, 48);
    tempo.raw = {static_cast<std::uint8_t>(period & 0xFF),
                 static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
    tempo.operand = period;
    track.events.push_back(tempo);
    Event note = makeEvent(0x00, Category::Note, 0);
    note.key = 60;
    note.duration = 48;
    note.deltaTime = 48;
    track.events.push_back(note);
    Event cutoff = makeEvent(akseq::codec::akao::kFilterCutoffOpcode, Category::Control, 0);
    cutoff.operandBytes = 1;
    cutoff.raw[0] = 64;
    cutoff.operand = 64;
    track.events.push_back(cutoff);
    Event resonance = makeEvent(akseq::codec::akao::kFilterResonanceOpcode, Category::Control, 12);
    resonance.operandBytes = 1;
    resonance.raw[0] = 72;
    resonance.operand = 72;
    track.events.push_back(resonance);
    // A LATER CUTOFF MUST NOT THROW THE RESONANCE AWAY. IT's resonance is channel state: a cutoff sweep
    // that follows a Z8x resonance command keeps that resonance until another resonance command changes it.
    Event cutoff2 = makeEvent(akseq::codec::akao::kFilterCutoffOpcode, Category::Control, 24);
    cutoff2.operandBytes = 1;
    cutoff2.raw[0] = 100;
    cutoff2.operand = 100;
    track.events.push_back(cutoff2);
    filterSequence.tracks.push_back(std::move(track));
    const PsxProjectionResult filterProjection = projectPsxSequence(filterSequence, nullptr, options);
    check(filterProjection.score.tracks.size() == 1, "filter: the track is projected");
    if (filterProjection.score.tracks.size() == 1) {
      const auto& lane = filterProjection.score.tracks[0].filters;
      check(lane.size() == 3, "filter: cutoff, resonance then cutoff make three hub points (got " +
                                  std::to_string(lane.size()) + ")");
      if (lane.size() == 3) {
        const double expectedCutoff = 100.0 * std::pow(2.0, 64.0 / 127.0 * 7.6438561897747247);
        check(std::abs(lane[0].cutoffHz - expectedCutoff) < 2.0,
              "filter: cutoff 64 on the documented 100 Hz..20 kHz curve (got " +
                  std::to_string(lane[0].cutoffHz) + ")");
        check(lane[0].enabled && lane[0].resonance == 0.0, "filter: the first point is enabled, no resonance");
        check(std::abs(lane[1].resonance - 72.0 / 127.0) < 1e-9,
              "filter: resonance 72 is normalized to 72/127 (got " + std::to_string(lane[1].resonance) + ")");
        // A RESONANCE MOVE STATES ONLY THE RESONANCE. The cutoff it applies to is the one already in force,
        // so the point must carry that cutoff forward; a zero/note-pitch cutoff here retunes the filter.
        check(std::abs(lane[1].cutoffHz - lane[0].cutoffHz) < 1e-9,
              "filter: a resonance-only point keeps the cutoff in force (got " +
                  std::to_string(lane[1].cutoffHz) + ", expected " + std::to_string(lane[0].cutoffHz) + ")");
        // AND THE MIRROR: a cutoff move states only the cutoff, so the resonance already in force must stay.
        // Without this, every Zxx cell after a Z8x command resets the resonance to zero and the resonance
        // never lands on an ordinary module (the owner's report: "it still sounds like the resonance isn't
        // landing"; cutoff works).
        check(std::abs(lane[2].resonance - 72.0 / 127.0) < 1e-9,
              "filter: a cutoff-only move keeps the resonance in force (got " +
                  std::to_string(lane[2].resonance) + ", expected " + std::to_string(72.0 / 127.0) + ")");
        check(lane[2].cutoffHz > lane[1].cutoffHz,
              "filter: the later cutoff moves the corner (got " + std::to_string(lane[2].cutoffHz) + ")");
      }
    }
  }

  std::printf("== psx projection: engine seek rebuilds the filter lane ==\n");
  {
    using namespace akseq::play;
    HubSchedule schedule;
    schedule.ticksPerQuarter = 48;
    schedule.tempoMap.push_back({0, 120.0});
    schedule.lengthTicks = 96;
    ScheduleTrack engineTrack;
    engineTrack.id = 0;
    akseq::hub::HubFilterPoint first;
    first.tick = 0;
    first.cutoffHz = 1000.0;
    first.enabled = true;
    akseq::hub::HubFilterPoint second;
    second.tick = 24;
    second.cutoffHz = 1000.0;
    second.resonance = 72.0 / 127.0;
    second.enabled = true;
    engineTrack.filters = {first, second};
    schedule.tracks.push_back(engineTrack);
    SdspEngineConfig engineConfig;
    engineConfig.sampleRate = 44100;
    engineConfig.maxVoices = 8;
    SdspEngine engine;
    std::string engineError;
    check(engine.configure(engineConfig, schedule, &engineError),
          "engine: configures the filter lane: " + engineError);
    std::vector<float> left(44100, 0.0f);
    std::vector<float> right(44100, 0.0f);
    engine.render(left.data(), right.data(), 44100);
    check(engine.filterAmountForTrackForCheck(0) == 72,
          "engine: one second reaches the resonance point");
    // A SEEK IS reset() + A PRE-ROLL FROM FRAME 0 (Playback::sdspSeekToFrame). The reset must clear the lane
    // cursor and the per-track state, or the pre-roll cannot rebuild them.
    engine.reset();
    check(engine.filterAmountForTrackForCheck(0) == -1,
          "engine: reset clears the remembered filter state (the lane must be replayed)");
    engine.render(left.data(), right.data(), 44100);
    check(engine.filterAmountForTrackForCheck(0) == 72,
          "engine: the seek pre-roll rebuilds activation and resonance");
  }

  std::printf("== psx projection: engine seekToFrame matches full pre-roll ==\n");
  {
    using namespace akseq::play;
    constexpr std::uint64_t kSeekFrame = 88200;  // 2 s at 44.1 kHz
    constexpr std::size_t kCompareFrames = 256;
    constexpr double kPi = 3.14159265358979323846;
    // THE MATERIAL: one one-shot voice and one looped voice, so the silent advance has to move both sample-cursor
    // laws as well as the envelopes and the level ramp.
    std::vector<std::int16_t> oneShotPcm(250000);
    for (std::size_t i = 0; i < oneShotPcm.size(); ++i) {
      oneShotPcm[i] = static_cast<std::int16_t>(
          std::lround(12000.0 * std::sin(2.0 * kPi * 220.0 * static_cast<double>(i) / 32000.0)));
    }
    std::vector<std::int16_t> loopPcm(20000);
    for (std::size_t i = 0; i < loopPcm.size(); ++i) {
      loopPcm[i] = static_cast<std::int16_t>(
          std::lround(9000.0 * std::sin(2.0 * kPi * 330.0 * static_cast<double>(i) / 32000.0)));
    }

    HubSchedule schedule;
    schedule.ticksPerQuarter = 48;
    schedule.tempoMap.push_back({0, 120.0});
    schedule.lengthTicks = 384;

    // Track 0: the one-shot voice. It is keyed off at 1 s (still releasing at 2 s), carries the filter lane
    // (cutoff at tick 0, amount 72 at tick 24) and a live volume move at tick 48.
    ScheduleTrack oneShotTrack;
    oneShotTrack.id = 0;
    ScheduleNote oneShotNote;
    oneShotNote.track = 0;
    oneShotNote.startTick = 0;
    oneShotNote.durationTicks = 96;
    oneShotNote.pitch = 60.0;
    oneShotNote.velocity = 0.8;
    oneShotTrack.notes.push_back(oneShotNote);
    akseq::hub::HubControlPoint volumeStart;
    volumeStart.tick = 0;
    volumeStart.param = akseq::hub::HubLevelParam::Volume;
    volumeStart.value = 0.5;
    akseq::hub::HubControlPoint volumeMove;
    volumeMove.tick = 48;
    volumeMove.param = akseq::hub::HubLevelParam::Volume;
    volumeMove.value = 0.9;
    oneShotTrack.controls = {volumeStart, volumeMove};
    akseq::hub::HubAdsrLane oneShotEnvelope;
    oneShotEnvelope.tick = 0;
    oneShotEnvelope.attackSeconds = 0.01;
    oneShotEnvelope.decaySeconds = 0.05;
    oneShotEnvelope.sustainLevel = 0.8;
    oneShotEnvelope.releaseSeconds = 1.5;
    oneShotTrack.envelopes.push_back(oneShotEnvelope);
    akseq::hub::HubFilterPoint filterOn;
    filterOn.tick = 0;
    filterOn.cutoffHz = 1000.0;
    filterOn.enabled = true;
    akseq::hub::HubFilterPoint filterResonance;
    filterResonance.tick = 24;
    filterResonance.cutoffHz = 1000.0;
    filterResonance.resonance = 72.0 / 127.0;
    filterResonance.enabled = true;
    oneShotTrack.filters = {filterOn, filterResonance};
    schedule.tracks.push_back(oneShotTrack);

    // Track 1: the looped voice, held across the seek.
    ScheduleTrack loopTrack;
    loopTrack.id = 1;
    ScheduleNote loopNote;
    loopNote.track = 1;
    loopNote.startTick = 0;
    loopNote.durationTicks = 240;
    loopNote.pitch = 67.0;
    loopNote.velocity = 0.7;
    loopNote.program = 0;
    loopNote.instrumentId = "test:loop";
    loopTrack.notes.push_back(loopNote);
    akseq::hub::HubAdsrLane loopEnvelope;
    loopEnvelope.tick = 0;
    loopEnvelope.attackSeconds = 0.005;
    loopEnvelope.decaySeconds = 0.05;
    loopEnvelope.sustainLevel = 0.9;
    loopEnvelope.releaseSeconds = 0.5;
    loopTrack.envelopes.push_back(loopEnvelope);
    schedule.tracks.push_back(loopTrack);

    akseq::hub::HubInstrument loopInstrument;
    loopInstrument.id = "test:loop";
    akseq::hub::HubRegion loopRegion;
    loopRegion.sample = "psx:smp:1";
    loopInstrument.regions.push_back(loopRegion);
    schedule.instruments.push_back(loopInstrument);
    akseq::hub::HubSample oneShotHubSample;
    oneShotHubSample.id = "psx:smp:0";
    oneShotHubSample.sampleRate = 32000;
    oneShotHubSample.rootKey = 60;
    akseq::hub::HubSample loopHubSample;
    loopHubSample.id = "psx:smp:1";
    loopHubSample.sampleRate = 32000;
    loopHubSample.rootKey = 60;
    schedule.samples = {oneShotHubSample, loopHubSample};

    SdspEngineConfig engineConfig;
    engineConfig.sampleRate = 44100;
    engineConfig.maxVoices = 8;
    SdspSampleSource oneShotSource;
    oneShotSource.pcm = oneShotPcm;
    SdspSampleSource loopSource;
    loopSource.pcm = loopPcm;
    loopSource.looped = true;
    loopSource.loopStartSamples = 1000;
    loopSource.loopEndSamples = 18000;
    engineConfig.samples = {oneShotSource, loopSource};

    // THE REFERENCE: an ordinary render all the way through, then the next 256 frames.
    SdspEngine reference;
    std::string engineError;
    check(reference.configure(engineConfig, schedule, &engineError),
          "engine seek: the reference configures: " + engineError);
    std::vector<float> prerollLeft(static_cast<std::size_t>(kSeekFrame), 0.0f);
    std::vector<float> prerollRight(static_cast<std::size_t>(kSeekFrame), 0.0f);
    reference.render(prerollLeft.data(), prerollRight.data(), prerollLeft.size());
    const std::size_t referenceVoices = reference.soundingVoiceCount();
    std::vector<float> referenceLeft(kCompareFrames, 0.0f);
    std::vector<float> referenceRight(kCompareFrames, 0.0f);
    reference.render(referenceLeft.data(), referenceRight.data(), referenceLeft.size());

    // THE SEEK: silent pre-roll to the same frame, then the same 256 frames.
    SdspEngine seeker;
    check(seeker.configure(engineConfig, schedule, &engineError),
          "engine seek: the seeker configures: " + engineError);
    seeker.seekToFrame(kSeekFrame);
    check(seeker.framesRendered() == kSeekFrame,
          "engine seek: the pre-roll lands on the exact frame (got " +
              std::to_string(seeker.framesRendered()) + ")");
    check(seeker.filterAmountForTrackForCheck(0) == 72,
          "engine seek: the filter lane is replayed (got " +
              std::to_string(seeker.filterAmountForTrackForCheck(0)) + ")");
    check(seeker.soundingVoiceCount() == referenceVoices,
          "engine seek: the same voices are sounding (got " +
              std::to_string(seeker.soundingVoiceCount()) + ", expected " + std::to_string(referenceVoices) + ")");
    std::vector<float> seekLeft(kCompareFrames, 0.0f);
    std::vector<float> seekRight(kCompareFrames, 0.0f);
    seeker.render(seekLeft.data(), seekRight.data(), seekLeft.size());
    float maxDiff = 0.0f;
    for (std::size_t i = 0; i < kCompareFrames; ++i) {
      maxDiff = std::max(maxDiff, std::fabs(seekLeft[i] - referenceLeft[i]));
      maxDiff = std::max(maxDiff, std::fabs(seekRight[i] - referenceRight[i]));
    }
    check(maxDiff <= 0.02f, "engine seek: the next 256 frames match a full pre-roll (max diff " +
                                std::to_string(maxDiff) + ")");
  }

  std::printf("== psx projection: 0xD8 tuning reaches the pitch lane ==\n");
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Track;
    Sequence tuningSequence;
    tuningSequence.ppqn = 48;
    Track track;
    track.endTick = 48;
    Event tempo = makeEvent(0xE8, Category::Tempo, 0);
    tempo.operandBytes = 2;
    const std::uint16_t period = periodForBpm(120.0, 48);
    tempo.raw = {static_cast<std::uint8_t>(period & 0xFF),
                 static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
    tempo.operand = period;
    track.events.push_back(tempo);
    Event note1 = makeEvent(0x00, Category::Note, 0);
    note1.key = 60;
    note1.duration = 12;
    note1.deltaTime = 12;
    track.events.push_back(note1);
    // raw 16 = +1.5 semitones (raw/128 octave * 12).
    Event tuning = makeEvent(0xD8, Category::Control, 12);
    tuning.operandBytes = 1;
    tuning.raw[0] = 16;
    tuning.operand = 16;
    track.events.push_back(tuning);
    Event note2 = makeEvent(0x00, Category::Note, 24);
    note2.key = 62;
    note2.duration = 24;
    note2.deltaTime = 24;
    track.events.push_back(note2);
    tuningSequence.tracks.push_back(std::move(track));
    const PsxProjectionResult tuningProjection = projectPsxSequence(tuningSequence, nullptr, options);
    check(tuningProjection.score.tracks.size() == 1, "tuning: the track is projected");
    if (tuningProjection.score.tracks.size() == 1) {
      const auto& slides = tuningProjection.score.tracks[0].slides;
      check(slides.size() == 2, "tuning: the 0xD8 change and the following note each get a slide (got " +
                                    std::to_string(slides.size()) + ")");
      if (slides.size() == 2) {
        check(std::abs(slides[0].endPitch - 61.5) < 1e-9,
              "tuning: 0xD8 raw 16 bends the sounding note to +1.5 semitones (got " +
                  std::to_string(slides[0].endPitch) + ")");
        check(std::abs(slides[1].endPitch - 63.5) < 1e-9,
              "tuning: the next note inherits the tuning register (got " +
                  std::to_string(slides[1].endPitch) + ")");
      }
      check(tuningProjection.score.tracks[0].notes.size() == 2, "tuning: both notes are projected");
    }

    // Mid-note 0xC0 + 0xD8 multi-semitone bend sweep + pre-note same-tick update check (DK Rap Track 16 law).
    Sequence sweepSeq;
    sweepSeq.ppqn = 48;
    Track sweepTrack;
    sweepTrack.endTick = 120;
    {
      Event sweepTempo = makeEvent(0xE8, Category::Tempo, 0);
      sweepTempo.operandBytes = 2;
      sweepTrack.events.push_back(sweepTempo);

      auto pushC0 = [&](int tick, int semitones) {
        Event e = makeEvent(0xC0, Category::Control, tick);
        e.operandBytes = 1;
        e.raw[0] = static_cast<std::uint8_t>(static_cast<std::int8_t>(semitones));
        e.operand = e.raw[0];
        sweepTrack.events.push_back(e);
      };
      auto pushD8 = [&](int tick, int rawByte) {
        Event e = makeEvent(0xD8, Category::Control, tick);
        e.operandBytes = 1;
        e.raw[0] = static_cast<std::uint8_t>(static_cast<std::int8_t>(rawByte));
        e.operand = e.raw[0];
        sweepTrack.events.push_back(e);
      };

      // Note 1 starts under -5 st (52 - 5 = 47.0), sweeps mid-note back up to 52.0 via 0xC0+0xD8.
      pushC0(0, -5);
      Event n1 = makeEvent(0x00, Category::Note, 10);
      n1.key = 52;
      n1.duration = 60;
      n1.deltaTime = 60;
      sweepTrack.events.push_back(n1);

      pushC0(20, -4);
      pushD8(20, -5);  // -4 - 0.46875 = -4.46875 st => 47.53125
      // At tick 30: -3.5 st -> C0=-4, D8=+5 (+0.46875) => 48.46875
      pushC0(30, -4);
      pushD8(30, 5);
      // At tick 40: -2.0 st -> C0=-2, D8=0 => 50.0
      pushC0(40, -2);
      pushD8(40, 0);
      // At tick 50: 0.0 st -> C0=0, D8=0 => 52.0
      pushC0(50, 0);
      pushD8(50, 0);

      // Pre-note same-tick update right before Note 2 at tick 80: must NOT leave a stale slide from Note 1!
      pushC0(80, -3);
      pushD8(80, 0);
      Event n2 = makeEvent(0x00, Category::Note, 80);
      n2.key = 60;
      n2.duration = 20;
      n2.deltaTime = 20;
      sweepTrack.events.push_back(n2);
    }
    sweepSeq.tracks.push_back(std::move(sweepTrack));
    const PsxProjectionResult sweepProj = projectPsxSequence(sweepSeq, nullptr, options);
    check(sweepProj.score.tracks.size() == 1, "bend sweep: track projected");
    if (sweepProj.score.tracks.size() == 1) {
      const auto& sTrack = sweepProj.score.tracks[0];
      check(sTrack.notes.size() == 2 && std::abs(sTrack.notes[0].pitch - 47.0) < 1e-9 &&
                std::abs(sTrack.notes[1].pitch - 57.0) < 1e-9,
            "bend sweep: both notes fold initial/updated 0xC0 correctly (47.0, 57.0)");
      // Slides at tick 20, 30, 40, 50 coalesced; NONE at tick 80 (since D8=0 after reset).
      double pitchAt50 = -1.0;
      bool anyAt80 = false;
      for (const auto& sl : sTrack.slides) {
        if (sl.tick == 50) pitchAt50 = sl.endPitch;
        if (sl.tick == 80) anyAt80 = true;
      }
      check(std::abs(pitchAt50 - 52.0) < 1e-6,
            "bend sweep: mid-note 0xC0+0xD8 sweep reaches 52.0 (+5 st), got " + std::to_string(pitchAt50));
      check(!anyAt80, "bend sweep: pre-note 0xC0/0xD8 at tick 80 emits no stale note-1 slide at tick 80");
    }
  }

  std::printf("== psx projection: the IT filter ramp in the software mixer ==\n");
  {
    using namespace akseq::play;
    HubSchedule rampSchedule;
    rampSchedule.sourceDriver = "it";
    rampSchedule.ticksPerQuarter = 48;
    rampSchedule.tempoMap.push_back({0, 120.0});
    rampSchedule.lengthTicks = 48;
    ScheduleTrack rampTrack;
    rampTrack.id = 0;
    akseq::hub::HubFilterPoint first;
    first.tick = 0;
    first.cutoffHz = 500.0;
    first.enabled = true;
    akseq::hub::HubFilterPoint second;
    second.tick = 24;
    second.cutoffHz = 8000.0;
    second.enabled = true;
    rampTrack.filters = {first, second};
    rampSchedule.tracks.push_back(rampTrack);
    const SoftwareMixerConfig mixerConfig;
    const AkaoBank emptyBank;
    SoftwareMixerRenderer stepRenderer(mixerConfig, emptyBank);
    std::string rampError;
    check(stepRenderer.configureFromPlan(rampSchedule, &rampError),
          "filter ramp: the IT software mixer configures for step points: " + rampError);
    // Zxx pattern steps (fadeTicks == 0) must hold flat until the next command rather than ramping across
    // the gap (rocksolid pattern 25/26 Z0F->Z7F jump).
    check(stepRenderer.filterEventCount() == 2,
          "filter ramp: IT step points (fadeTicks == 0) are not interpolated across the gap (got " +
              std::to_string(stepRenderer.filterEventCount()) + ")");
    // An explicit fade (fadeTicks > 0) subdivides the transition cleanly.
    rampSchedule.tracks[0].filters[1].fadeTicks = 24;
    SoftwareMixerRenderer itRenderer(mixerConfig, emptyBank);
    check(itRenderer.configureFromPlan(rampSchedule, &rampError),
          "filter ramp: the IT software mixer configures: " + rampError);
    check(itRenderer.filterEventCount() > 2,
          "filter ramp: an explicit IT fade (fadeTicks > 0) is subdivided (got " +
              std::to_string(itRenderer.filterEventCount()) + ")");
    check(std::abs(itRenderer.appliedMasterVolumeForCheck() - 0.5 * 0.85) < 1e-9,
          "filter ramp: a filtered IT plan gets 15% headroom (got " +
              std::to_string(itRenderer.appliedMasterVolumeForCheck()) + ")");
    rampSchedule.sourceDriver = "ff7";
    SoftwareMixerRenderer otherRenderer(mixerConfig, emptyBank);
    check(otherRenderer.configureFromPlan(rampSchedule, &rampError),
          "filter ramp: a non-IT software mixer configures");
    check(otherRenderer.filterEventCount() == 2,
          "filter ramp: a non-IT source keeps one event per lane point (got " +
              std::to_string(otherRenderer.filterEventCount()) + ")");
    check(std::abs(otherRenderer.appliedMasterVolumeForCheck() - 0.5) < 1e-9,
          "filter ramp: a non-IT plan keeps the caller's master volume");
  }

  std::printf("== psx projection: IT note-off release floor ==\n");
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Track;
    Sequence releaseSequence;
    releaseSequence.ppqn = 48;
    Track track;
    track.endTick = 48;
    Event tempo = makeEvent(0xE8, Category::Tempo, 0);
    tempo.operandBytes = 2;
    const std::uint16_t period = periodForBpm(120.0, 48);
    tempo.raw = {static_cast<std::uint8_t>(period & 0xFF),
                 static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
    tempo.operand = period;
    track.events.push_back(tempo);
    Event note = makeEvent(0x00, Category::Note, 0);
    note.key = 60;
    note.duration = 24;
    note.deltaTime = 24;
    track.events.push_back(note);
    Event release = makeEvent(0xB2, Category::Control, 0);
    release.operandBytes = 1;
    release.raw[0] = 0;  // a zero-release note-off is a hard cut
    release.operand = 0;
    track.events.push_back(release);
    releaseSequence.tracks.push_back(std::move(track));
    PsxProjectionOptions itOptions;
    itOptions.sourceDriver = "it";
    const PsxProjectionResult projected = projectPsxSequence(releaseSequence, nullptr, itOptions);
    check(projected.score.tracks.size() == 1, "release floor: the track is projected");
    if (projected.score.tracks.size() == 1) {
      const auto& lanes = projected.score.tracks[0].envelopes;
      check(!lanes.empty() && lanes.front().releaseSeconds >= 0.005,
            "release floor: an IT zero release becomes at least 5 ms");
    }
  }

  std::printf("== psx projection: realize -> project ADSR modes (0xBF) & pre-note slide ==\n");
  {
    using akseq::hub::HubAdsrLane;
    using akseq::hub::HubNote;
    using akseq::hub::HubPitchSlide;
    using akseq::hub::HubScore;
    using akseq::hub::HubTempoPoint;
    using akseq::hub::HubTrack;

    HubScore realizeScore;
    realizeScore.timing.ticksPerQuarter = 48;
    realizeScore.timing.tempoMap.push_back(HubTempoPoint{0, 120.0});
    realizeScore.timing.lengthTicks = 240;

    HubTrack sustained;
    sustained.id = 0;
    sustained.notes.push_back(HubNote{96, 48, 77, 0.8});
    sustained.slides.push_back(HubPitchSlide{0, 1, 77.0});
    HubAdsrLane susEnv;
    susEnv.tick = 96;
    susEnv.attackSeconds = 0.0;
    susEnv.decaySeconds = 0.30;
    susEnv.sustainLevel = 1.0;
    susEnv.releaseSeconds = 0.528;
    sustained.envelopes.push_back(susEnv);
    realizeScore.tracks.push_back(sustained);

    HubTrack pluck;
    pluck.id = 1;
    pluck.notes.push_back(HubNote{0, 24, 37, 0.8});
    HubAdsrLane pluckEnv;
    pluckEnv.tick = 0;
    pluckEnv.attackSeconds = 0.0;
    pluckEnv.decaySeconds = 1.193;
    pluckEnv.sustainLevel = 0.0;
    pluckEnv.releaseSeconds = 1.493;
    pluck.envelopes.push_back(pluckEnv);
    realizeScore.tracks.push_back(pluck);

    akseq::hub::PsxRealizeOptions ff9Opts;
    ff9Opts.targetDriverId = "ff9";
    const akseq::hub::PsxRealizeResult realized = akseq::hub::realizePsxSequence(realizeScore, ff9Opts);
    check(realized.ok && realized.sequence.tracks.size() == 2,
          "realize ff9: realizes both tracks cleanly");

    int tuningCount = 0;
    int bfCount = 0;
    std::uint8_t susReleaseRate = 0;
    std::uint8_t susReleaseMode = 0;
    for (const auto& ev : realized.sequence.tracks[0].events) {
      if (ev.opcode == 0xD8) ++tuningCount;
      if (ev.opcode == 0xB2) susReleaseRate = ev.raw[0];
      if (ev.opcode == 0xBF) {
        ++bfCount;
        susReleaseMode = ev.raw[0];
      }
    }
    check(tuningCount == 0,
          "pre-note slide anchored to earliest note emits 0 Tuning (0xD8) events");
    check(bfCount == 1 && susReleaseMode == 7 && susReleaseRate == 12,
          "realize ff9 emits 0xBF=7 (exp) with RR=12 for 0.528 s release");

    const PsxProjectionResult roundTrip = projectPsxSequence(realized.sequence, nullptr, options);
    check(roundTrip.score.tracks.size() == 2, "round-trip: projects both realized tracks");
    if (roundTrip.score.tracks.size() == 2) {
      const auto& t0Env = roundTrip.score.tracks[0].envelopes;
      const auto& t1Env = roundTrip.score.tracks[1].envelopes;
      check(!t0Env.empty() && !t0Env.front().exponentialAttack,
            "round-trip: 0xB7=1 (linear) projects back as linear attack");
      check(!t0Env.empty() && t0Env.front().releaseSeconds > 0.45 && t0Env.front().releaseSeconds < 0.56,
            "round-trip: 0xBF + 0xB2 restores ~0.505 s exponential release");
      check(!t1Env.empty() && t1Env.front().releaseSeconds > 1.20 && t1Env.front().releaseSeconds < 1.80,
            "round-trip: SL=0 exponential release stays ~1.49 s (never 23.8 s)");
    }

    // Verify velocity->volume scaling and exact V3 durations with no gap overrun on ff9.
    {
      HubScore syncVelScore;
      syncVelScore.timing.ticksPerQuarter = 48;
      syncVelScore.timing.lengthTicks = 128;
      HubTrack tr;
      tr.id = 0;
      tr.endTick = 128;
      HubControlPoint vol;
      vol.tick = 0;
      vol.param = HubLevelParam::Volume;
      vol.value = 0.8;  // 0.8 * 127 = 101.6
      tr.controls.push_back(vol);
      tr.notes.push_back(HubNote{0, 10, 60.0, 0.5});   // scaled Vol: round(0.8*0.5*127)=51, gap=8
      tr.notes.push_back(HubNote{8, 10, 62.0, 1.0});   // scaled Vol: round(0.8*1.0*127)=102
      tr.notes.push_back(HubNote{18, 12, 64.0, 0.25}); // scaled Vol: round(0.8*0.25*127)=25
      syncVelScore.tracks.push_back(tr);

      const akseq::hub::PsxRealizeResult ff9Sync = akseq::hub::realizePsxSequence(syncVelScore, ff9Opts);
      std::vector<std::uint8_t> vols;
      std::vector<std::int32_t> noteDeltas;
      for (const auto& ev : ff9Sync.sequence.tracks[0].events) {
        if (ev.opcode == 0xA3) vols.push_back(ev.raw[0]);
        if (ev.category == akseq::codec::akao::Category::Note) noteDeltas.push_back(ev.deltaTime);
      }
      check(vols.size() == 3 && vols[0] == 51 && vols[1] == 102 && vols[2] == 25,
            "realize ff9 merges track volume and per-note velocity into 0xA3 Volume");
      check(noteDeltas.size() == 3 && noteDeltas[0] == 8 && noteDeltas[1] == 10 && noteDeltas[2] == 12,
            "realize ff9 keeps exact durations and caps deltaTime at gapToNext (no overrun)");

      akseq::hub::PsxRealizeOptions itOpts;
      itOpts.targetDriverId = "it";
      const akseq::hub::PsxRealizeResult itRes = akseq::hub::realizePsxSequence(syncVelScore, itOpts);
      std::vector<std::uint8_t> itVols;
      for (const auto& ev : itRes.sequence.tracks[0].events) {
        if (ev.opcode == 0xA3) itVols.push_back(ev.raw[0]);
      }
      check(itVols.size() == 1 && itVols[0] == 102,
            "realize it leaves base volume unscaled (native velocity preserved per note)");
    }

    akseq::hub::PsxRealizeOptions ff5Opts;
    ff5Opts.targetDriverId = "ff5";
    const akseq::hub::PsxRealizeResult ff5Realized = akseq::hub::realizePsxSequence(realizeScore, ff5Opts);
    int ff5Disallowed = 0;
    for (const auto& ev : ff5Realized.sequence.tracks[0].events) {
      if (ev.opcode == 0xB2 || ev.opcode == 0xB7 || ev.opcode == 0xBB || ev.opcode == 0xBF) {
        ++ff5Disallowed;
      }
    }
    check(ff5Disallowed == 0, "realize ff5 omits 0xB2/0xB7/0xBB/0xBF commands");
  }

  std::printf("== psx projection: empty document and missing bank ==\n");
  {
    const Sequence empty;
    const PsxProjectionResult none = projectPsxSequence(empty, nullptr, options);
    check(none.score.tracks.empty(), "empty: no tracks are invented");
    check(none.score.instruments.empty() && none.score.samples.empty(), "empty: no bank artifacts");
    std::string noneText;
    for (const std::string& line : none.report) noneText += line + "\n";
    check(noneText.find("no bank supplied") != std::string::npos,
          "empty: the missing bank is named in the report");
  }

  std::printf("== ff9 encode: FE 14 multi-region key-split preserves non-zero sustainMode ==\n");
  {
    akseq::driver::registerBuiltinDrivers();
    const akseq::driver::OutputDriver* ff9Driver = akseq::driver::outputDriverById("ff9");
    check(ff9Driver != nullptr, "ff9 output driver is registered");
    if (ff9Driver != nullptr) {
      HubScore multiScore;
      multiScore.timing.ticksPerQuarter = 48;
      multiScore.timing.lengthTicks = 96;
      multiScore.timing.tempoMap.push_back(HubTempoPoint{0, 120.0});
      HubTrack tr;
      tr.id = 0;
      tr.endTick = 96;
      HubProgramChange pc;
      pc.tick = 0;
      pc.program = 0;
      tr.programs.push_back(pc);
      HubAdsrLane env;
      env.tick = 0;
      env.attackSeconds = 0.0;
      env.decaySeconds = 0.3;
      env.sustainLevel = 1.0;
      env.releaseSeconds = 0.25;
      tr.envelopes.push_back(env);
      tr.notes.push_back(HubNote{0, 24, 53.0, 0.8});   // low region: art 0
      tr.notes.push_back(HubNote{48, 24, 72.0, 0.8});  // high region: art 1
      multiScore.tracks.push_back(tr);

      akseq::hub::PsxRealizeOptions ff9Opts;
      ff9Opts.targetDriverId = "ff9";
      const akseq::hub::PsxRealizeResult realized = akseq::hub::realizePsxSequence(multiScore, ff9Opts);
      check(realized.ok, "ff9 multi-region test sequence realizes");

      akseq::play::AkaoBank ff9Bank;
      ff9Bank.spuDest = 0x3100;
      // 2 silent 16-byte ADPCM blocks
      ff9Bank.samples.assign(32, 0);
      ff9Bank.samples[1] = 0x01;
      ff9Bank.samples[17] = 0x01;
      for (int a = 0; a < 2; ++a) {
        akseq::play::AkaoArticulation art;
        art.spuStart = static_cast<std::uint32_t>(0x3100 + a * 16);
        art.spuLoop = art.spuStart;
        art.unityKey = a == 0 ? 53 : 72;
        // Simulate sustainMode == 0 (hold / linear-inc bit 0) which used to terminate FF9's MIPS region scan.
        art.adsrFields = {0, 15, 15, 127, 12, 0, 0, 4};
        art.adsr = akseq::play::adsrFromFields(art.adsrFields.data());
        ff9Bank.articulations.push_back(art);
        ff9Bank.programMap.push_back(a);
      }
      akseq::config::BankInstrumentLayout layout;
      layout.regions.push_back(akseq::config::BankRegionLayout{0, 0, 56});
      layout.regions.push_back(akseq::config::BankRegionLayout{1, 57, 127});
      ff9Bank.instrumentLayout.push_back(std::move(layout));

      const std::vector<std::uint8_t> driverBaseBytes(0xF0000u, 0);
      akseq::driver::OutputRequest req;
      req.sequence = &realized.sequence;
      req.bank = &ff9Bank;
      req.driverBase = driverBaseBytes;
      const auto encoded = ff9Driver->encode(req);
      check(encoded.ok(), "ff9 encode succeeds for multi-region declared instrument set");
      if (encoded.ok()) {
        std::vector<std::uint8_t> image(0xF0000u, 0);
        image.insert(image.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
        const auto parsed = akseq::codec::akao::importFf9(image, 0x80010000u);
        check(parsed.ok() && parsed.value.sourceInstruments.hasInstrumentSet &&
                  !parsed.value.sourceInstruments.instruments.empty(),
              "re-imported FF9 image carries a valid declared instrument set");
        if (parsed.ok() && !parsed.value.sourceInstruments.instruments.empty()) {
          const auto& regs = parsed.value.sourceInstruments.instruments[0].regions;
          check(regs.size() == 2, "slot 0 preserves both key-split regions after encode");
          check(regs.size() == 2 && regs[0].art == 0 && regs[1].art == 1 &&
                    regs[0].sustainMode != 0 && regs[1].sustainMode != 0,
                "every FF9 slot region writes non-zero sustainMode so hardware never halts scan on region 0");
        }
      }
    }
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
