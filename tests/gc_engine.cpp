// Akao Sequencer — the GameCube DSP engine's own test (docs/189 P5, docs/194/195).
//
// Synthetic material, no game data: two GC-native PCM samples, two instruments that name them by their HUB
// identities ("gc:1:sine-a" / "gc:1:sine-b", which are NOT "psx:smp:N" ordinals), a two-track plan. The checks
// fail if the explicit sample-id table is dropped (notes would count as missing), if the engine does not sound
// (silence), or if two renders of the same plan differ (the deterministic contract every renderer test pins).
#include "akseq/play/gc_engine.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL  %s\n", what);
    ++failures;
  } else {
    std::printf("PASS  %s\n", what);
  }
}

std::vector<std::int16_t> tone(double hz, std::uint32_t rate, std::size_t frames) {
  std::vector<std::int16_t> out(frames);
  for (std::size_t i = 0; i < frames; ++i) {
    out[i] = static_cast<std::int16_t>(12000.0 * std::sin(2.0 * 3.141592653589793 * hz * static_cast<double>(i) /
                                                          static_cast<double>(rate)));
  }
  return out;
}

}  // namespace

int main() {
  auto material = std::make_shared<akseq::play::GcNativeMaterial>();
  akseq::play::GcNativeSample a;
  a.id = "gc:1:sine-a";
  a.pcm = tone(440.0, 32000, 32000);
  a.sampleRate = 32000;
  a.rootKey = 60;
  material->samples.push_back(std::move(a));
  akseq::play::GcNativeSample b;
  b.id = "gc:1:sine-b";
  b.pcm = tone(220.0, 32000, 32000);
  b.sampleRate = 32000;
  b.rootKey = 60;
  material->samples.push_back(std::move(b));

  akseq::play::GcDspEngineConfig config;
  config.sampleRate = 44100;
  config.maxVoices = 16;
  config.material = material;

  akseq::play::HubSchedule schedule;
  schedule.ticksPerQuarter = 48;
  schedule.lengthTicks = 96;
  schedule.tempoMap.push_back({.tick = 0, .bpm = 120.0});
  akseq::play::ScheduleTrack one;
  one.id = 1;
  akseq::play::ScheduleNote first;
  first.track = 1;
  first.startTick = 0;
  first.durationTicks = 48;
  first.pitch = 60.0;
  first.velocity = 1.0;
  first.program = 0;
  first.instrumentId = "gc:1:program0";
  one.notes.push_back(first);
  schedule.tracks.push_back(one);
  akseq::play::ScheduleTrack two;
  two.id = 2;
  akseq::play::ScheduleNote second;
  second.track = 2;
  second.startTick = 48;
  second.durationTicks = 48;
  second.pitch = 67.0;
  second.velocity = 1.0;
  second.program = 1;
  second.instrumentId = "gc:1:program1";
  two.notes.push_back(second);
  schedule.tracks.push_back(two);

  akseq::hub::HubInstrument instrumentA;
  instrumentA.id = "gc:1:program0";
  instrumentA.regions.push_back({.lowKey = 0, .highKey = 127, .sample = "gc:1:sine-a", .volume = 1.0});
  schedule.instruments.push_back(instrumentA);
  akseq::hub::HubInstrument instrumentB;
  instrumentB.id = "gc:1:program1";
  instrumentB.regions.push_back({.lowKey = 0, .highKey = 127, .sample = "gc:1:sine-b", .volume = 1.0});
  schedule.instruments.push_back(instrumentB);
  for (int i = 0; i < 2; ++i) {
    akseq::hub::HubSample sample;
    sample.id = i == 0 ? "gc:1:sine-a" : "gc:1:sine-b";
    sample.encoding = "gc_adpcm4";
    sample.sampleRate = 32000;
    sample.rootKey = 60;
    schedule.samples.push_back(sample);
  }

  akseq::play::GcDspRenderer renderer(config);
  std::string error;
  check(renderer.configureFromPlan(schedule, &error), "the GC engine configures from a hub plan");
  if (!error.empty()) std::printf("      engine error: %s\n", error.c_str());
  check(renderer.nativeSamples() == 2, "both native samples are carried");
  check(renderer.plannedNotes() == 2 && renderer.plannedNotesWithSample() == 2,
        "both planned notes resolve through the explicit sample-id table");

  std::vector<float> left(44100, 0.0f);
  std::vector<float> right(44100, 0.0f);
  renderer.render(left.data(), right.data(), left.size());
  double energy = 0.0;
  float peak = 0.0f;
  for (std::size_t i = 0; i < left.size(); ++i) {
    energy += std::abs(left[i]) + std::abs(right[i]);
    peak = std::max(peak, std::max(std::abs(left[i]), std::abs(right[i])));
  }
  check(energy > 1.0 && peak > 0.001f, "the GC engine renders audible audio");
  check(renderer.status().notesStarted >= 1, "the engine reports started notes");
  check(renderer.soundingVoiceCount() <= static_cast<std::size_t>(config.maxVoices),
        "the voice count stays inside the engine's pool");

  std::vector<float> left2(44100, 0.0f);
  std::vector<float> right2(44100, 0.0f);
  renderer.reset();
  renderer.render(left2.data(), right2.data(), left2.size());
  check(left == left2 && right == right2, "two renders of the same plan are identical");

  // THE TWO INSTRUMENTS MUST SOUND DIFFERENT (the user's "all the same sound", 2026-11-14). A plan with only
  // the second track's note names the second sample; if the engine ignored the sample-id table the two plans
  // would render identical PCM. Compare a render of each single-note plan.
  akseq::play::HubSchedule secondOnly = schedule;
  secondOnly.tracks.clear();
  secondOnly.tracks.push_back(two);
  akseq::play::GcDspRenderer secondRenderer(config);
  std::string secondError;
  check(secondRenderer.configureFromPlan(secondOnly, &secondError),
        "the engine configures a second instrument-only plan");
  akseq::play::HubSchedule firstOnly = schedule;
  firstOnly.tracks.clear();
  firstOnly.tracks.push_back(one);
  akseq::play::GcDspRenderer firstRenderer(config);
  std::string firstError;
  check(firstRenderer.configureFromPlan(firstOnly, &firstError),
        "the engine configures a first instrument-only plan");
  std::vector<float> firstLeft(22050, 0.0f);
  std::vector<float> firstRight(22050, 0.0f);
  std::vector<float> secondLeft(22050, 0.0f);
  std::vector<float> secondRight(22050, 0.0f);
  firstRenderer.render(firstLeft.data(), firstRight.data(), firstLeft.size());
  secondRenderer.render(secondLeft.data(), secondRight.data(), secondLeft.size());
  double difference = 0.0;
  for (std::size_t i = 0; i < firstLeft.size(); ++i) {
    difference += std::abs(static_cast<double>(firstLeft[i]) - static_cast<double>(secondLeft[i]));
  }
  check(difference > 0.1, "two instruments render different PCM (the sample-id mapping is used)");

  // MUTE/SOLO MUST REACH THE NATIVE ENGINE (user, 2026-11-14: "I can't solo tracks"). Solo is the shell's
  // effective mask: every track but the soloed one is muted. The soloed track-1 render must equal a plan that only
  // contains track 1, and muting all tracks must render silence.
  renderer.reset();
  renderer.setMutedTracks(~(std::uint64_t{1} << 1));  // solo track 1
  std::vector<float> soloLeft(22050, 0.0f);
  std::vector<float> soloRight(22050, 0.0f);
  renderer.render(soloLeft.data(), soloRight.data(), soloLeft.size());
  firstRenderer.reset();
  std::vector<float> firstAgain(22050, 0.0f);
  std::vector<float> firstAgainRight(22050, 0.0f);
  firstRenderer.render(firstAgain.data(), firstAgainRight.data(), firstAgain.size());
  double soloDifference = 0.0;
  for (std::size_t i = 0; i < soloLeft.size(); ++i) {
    soloDifference += std::abs(static_cast<double>(soloLeft[i]) - static_cast<double>(firstAgain[i]));
  }
  check(soloDifference < 0.001, "soloing track 1 renders the same PCM as a track-1-only plan");

  renderer.reset();
  renderer.setMutedTracks(~std::uint64_t{0});
  std::vector<float> mutedLeft(11025, 0.0f);
  std::vector<float> mutedRight(11025, 0.0f);
  renderer.render(mutedLeft.data(), mutedRight.data(), mutedLeft.size());
  double mutedEnergy = 0.0;
  for (std::size_t i = 0; i < mutedLeft.size(); ++i) {
    mutedEnergy += std::abs(mutedLeft[i]) + std::abs(mutedRight[i]);
  }
  check(mutedEnergy == 0.0, "muting every track renders silence on the GC engine");

  // A LOOPED SAMPLE'S ATTACK PREFIX MUST BE SOUNDED (docs/194 §194.11, the user's "the samples do sound like they
  // have no attacks" and "a lot of notes have silence before they play"). The sample below is a loud 4000-frame
  // attack followed by a quiet loop [4000,12000). The engine used to wind every read below loopStart to loopStart,
  // so the note began at the loop point: the first window was the quiet loop level, and on a real bank whose loop
  // point sits at a zero crossing the whole note started with silence. The checks fail if that clamp returns.
  {
    auto loopMaterial = std::make_shared<akseq::play::GcNativeMaterial>();
    akseq::play::GcNativeSample looped;
    looped.id = "gc:1:attack-loop";
    looped.pcm.resize(12000);
    for (std::size_t i = 0; i < 4000; ++i) {
      looped.pcm[i] = static_cast<std::int16_t>(
          20000.0 * std::sin(2.0 * 3.141592653589793 * 440.0 * static_cast<double>(i) / 44100.0));
    }
    for (std::size_t i = 4000; i < looped.pcm.size(); ++i) {
      looped.pcm[i] = static_cast<std::int16_t>(
          100.0 * std::sin(2.0 * 3.141592653589793 * 440.0 * static_cast<double>(i) / 44100.0));
    }
    looped.looped = true;
    looped.loopStart = 4000;
    looped.loopEnd = 12000;
    looped.sampleRate = 44100;
    looped.rootKey = 60;
    loopMaterial->samples.push_back(std::move(looped));

    akseq::play::GcDspEngineConfig loopConfig;
    loopConfig.sampleRate = 44100;
    loopConfig.maxVoices = 4;
    loopConfig.material = loopMaterial;
    // THE LOOP LAW IS TESTED DRY: the AUX room's wet tail of the loud prefix would raise the quiet loop-body
    // window and turn this check into a room-level measurement (the room has its own checks below).
    loopConfig.auxReverb = false;
    akseq::play::HubSchedule loopPlan;
    loopPlan.ticksPerQuarter = 48;
    loopPlan.lengthTicks = 96;
    loopPlan.tempoMap.push_back({.tick = 0, .bpm = 120.0});
    akseq::play::ScheduleTrack loopTrack;
    loopTrack.id = 0;
    akseq::play::ScheduleNote loopNote;
    loopNote.track = 0;
    loopNote.startTick = 0;
    loopNote.durationTicks = 96;
    loopNote.pitch = 60.0;
    loopNote.velocity = 1.0;
    loopNote.program = 0;
    loopNote.instrumentId = "gc:1:loop-program";
    loopTrack.notes.push_back(loopNote);
    loopPlan.tracks.push_back(loopTrack);
    akseq::hub::HubInstrument loopInstrument;
    loopInstrument.id = "gc:1:loop-program";
    loopInstrument.regions.push_back(
        {.lowKey = 0, .highKey = 127, .sample = "gc:1:attack-loop", .volume = 1.0});
    loopPlan.instruments.push_back(loopInstrument);
    akseq::hub::HubSample loopSample;
    loopSample.id = "gc:1:attack-loop";
    loopSample.encoding = "gc_adpcm4";
    loopSample.sampleRate = 44100;
    loopSample.rootKey = 60;
    loopPlan.samples.push_back(loopSample);
    akseq::play::GcDspRenderer loopRenderer(loopConfig);
    std::string loopError;
    check(loopRenderer.configureFromPlan(loopPlan, &loopError), "the looped-attack plan configures");
    std::vector<float> loopLeft(17640, 0.0f);
    std::vector<float> loopRight(17640, 0.0f);
    loopRenderer.render(loopLeft.data(), loopRight.data(), loopLeft.size());
    const auto rmsOf = [&loopLeft](std::size_t first, std::size_t count) {
      double sum = 0.0;
      for (std::size_t i = first; i < first + count && i < loopLeft.size(); ++i) {
        sum += static_cast<double>(loopLeft[i]) * loopLeft[i];
      }
      return std::sqrt(sum / static_cast<double>(count));
    };
    check(rmsOf(0, 441) > 0.02, "a looped sample's attack prefix is heard at the note's start");
    check(rmsOf(13230, 441) < 0.01, "the quiet loop body is heard after the prefix (not instead of it)");
  }

  // THE AX AUX ROOM (docs/194 §194.13). The engine taps every voice onto the AUX bus and the clean-room room's
  // return rings after the last note; the same plan with `auxReverb = false` must be silent in the tail (the
  // renderer's previous dry behaviour), and two renders of the room must be identical. The tail window is
  // 1.6-1.8 s, after both example notes (0-1.0 s) and their 0.1 s release.
  {
    akseq::play::GcDspEngineConfig roomConfig;
    roomConfig.sampleRate = 44100;
    roomConfig.maxVoices = 8;
    roomConfig.material = material;
    roomConfig.auxReverb = true;
    // THE ROOM IS DRY UNLESS THE CALLER CHOOSES IT (2026-11-28): `51e5da4c` made the aux bus source-driven ("a
    // track/note with no source send is dry") and `d1d0263c` added `auxStandInSend` for a room the user explicitly
    // picks (0.35). This fixture has no source sends, so without the stand-in the bus has no input and the tail
    // check below could only fail - it was left asserting the pre-`51e5da4c` law.
    roomConfig.auxStandInSend = 0.35;
    akseq::play::GcDspRenderer roomRenderer(roomConfig);
    std::string roomError;
    check(roomRenderer.configureFromPlan(schedule, &roomError), "the AUX room plan configures");
    std::vector<float> roomLeft(110250, 0.0f);
    std::vector<float> roomRight(110250, 0.0f);
    roomRenderer.render(roomLeft.data(), roomRight.data(), roomLeft.size());
    const auto rmsOf = [](const std::vector<float>& data, std::size_t first, std::size_t count) {
      double sum = 0.0;
      for (std::size_t i = first; i < first + count && i < data.size(); ++i) {
        sum += static_cast<double>(data[i]) * data[i];
      }
      return std::sqrt(sum / static_cast<double>(count));
    };
    const double wetTail = rmsOf(roomLeft, 70560, 8820);
    check(wetTail > 1e-5, "the AUX room rings after the last note (wet tail present)");
    std::vector<float> roomLeft2(110250, 0.0f);
    std::vector<float> roomRight2(110250, 0.0f);
    roomRenderer.reset();
    roomRenderer.render(roomLeft2.data(), roomRight2.data(), roomLeft2.size());
    check(roomLeft == roomLeft2 && roomRight == roomRight2, "two AUX-room renders are identical");
    akseq::play::GcDspEngineConfig dryConfig = roomConfig;
    dryConfig.auxReverb = false;
    akseq::play::GcDspRenderer dryRenderer(dryConfig);
    std::string dryError;
    check(dryRenderer.configureFromPlan(schedule, &dryError), "the dry plan configures");
    std::vector<float> dryLeft(110250, 0.0f);
    std::vector<float> dryRight(110250, 0.0f);
    dryRenderer.render(dryLeft.data(), dryRight.data(), dryLeft.size());
    check(rmsOf(dryLeft, 70560, 8820) < 1e-6, "with the AUX room disabled the tail is silent (dry path intact)");
  }

  // THE DRUM PITCH MULTIPLIER REACHES THE ENGINE (docs/194 §194.7, the objective's "Pmap pitch"). The same drum
  // note (a 440 Hz sine rooted at key 60, played on drum key 36) must sound an octave higher when the selected
  // region's pitchRatio is 2.0 than when it is 1.0. The old engine always played a drum at the sample's root key,
  // so the ratio was ignored; counting zero crossings makes the failure audible rather than structural.
  {
    auto drumMaterial = std::make_shared<akseq::play::GcNativeMaterial>();
    akseq::play::GcNativeSample drum;
    drum.id = "gc:1:sine-drum";
    drum.pcm = tone(440.0, 32000, 32000);
    drum.sampleRate = 32000;
    drum.rootKey = 60;
    drumMaterial->samples.push_back(std::move(drum));
    const auto renderDrum = [&](double pitchRatio) {
      akseq::play::GcDspEngineConfig drumConfig;
      drumConfig.sampleRate = 44100;
      drumConfig.maxVoices = 8;
      drumConfig.material = drumMaterial;
      drumConfig.auxReverb = false;  // the dry path, so the room's tail cannot colour the crossing count
      akseq::play::HubSchedule drumSchedule;
      drumSchedule.ticksPerQuarter = 48;
      drumSchedule.lengthTicks = 192;
      drumSchedule.tempoMap.push_back({.tick = 0, .bpm = 120.0});
      akseq::play::ScheduleTrack track;
      track.id = 1;
      akseq::play::ScheduleNote note;
      note.track = 1;
      note.startTick = 0;
      note.durationTicks = 96;
      note.pitch = 36.0;
      note.velocity = 1.0;
      note.program = 0;
      note.instrumentId = "gc:1:drum";
      note.percussion = true;
      track.notes.push_back(note);
      drumSchedule.tracks.push_back(track);
      akseq::hub::HubInstrument drums;
      drums.id = "gc:1:drum";
      drums.kind = akseq::hub::HubInstrument::Kind::Drum;
      drums.regions.push_back({.lowKey = 36, .highKey = 36, .sample = "gc:1:sine-drum", .volume = 1.0,
                               .pitchRatio = pitchRatio});
      drumSchedule.instruments.push_back(drums);
      akseq::hub::HubSample sample;
      sample.id = "gc:1:sine-drum";
      sample.encoding = "gc_adpcm4";
      sample.sampleRate = 32000;
      sample.rootKey = 60;
      drumSchedule.samples.push_back(sample);
      akseq::play::GcDspRenderer renderer(drumConfig);
      std::string drumError;
      check(renderer.configureFromPlan(drumSchedule, &drumError), "the drum pitch-ratio plan configures");
      std::vector<float> out(44100, 0.0f);
      std::vector<float> right(44100, 0.0f);
      renderer.render(out.data(), right.data(), out.size());
      return out;
    };
    const auto frequencyOf = [](const std::vector<float>& data) {
      std::size_t crossings = 0;
      for (std::size_t i = 4411; i < 13230; ++i) {  // 0.1 .. 0.3 s, after the attack
        if ((data[i - 1] < 0.0f) != (data[i] < 0.0f)) ++crossings;
      }
      return static_cast<double>(crossings) / (2.0 * 0.2);
    };
    const double unity = frequencyOf(renderDrum(1.0));
    const double doubled = frequencyOf(renderDrum(2.0));
    std::printf("      drum-pitch frequencies: unity %.1f Hz, ratio 2.0 %.1f Hz\n", unity, doubled);
    check(unity > 400.0 && unity < 480.0,
          "a unity drum region plays the 440 Hz sine at 440 Hz (no transposition; the 32 kHz->44.1 kHz step "
          "compensates the rate)");
    check(doubled > 1.9 * unity && doubled < 2.1 * unity,
          "a 2.0 Pmap pitch ratio plays the same drum an octave higher (the ratio reaches the step)");
  }

  // THE PER-TRACK AUX SEND (docs/194 §194.13; the user's "shop04 has a lot of reverb but in the game it sounds
  // like a delay"). The source's register 2 is projected as a ReverbSend control; the GC engine weights the AUX
  // bus by it, so a track that states send 0 produces no wet tail while a track that states 1.0 does. The check
  // fails on the old engine, which sent every voice at full weight.
  {
    auto sendMaterial = std::make_shared<akseq::play::GcNativeMaterial>();
    akseq::play::GcNativeSample toneSample;
    toneSample.id = "gc:1:sine-send";
    toneSample.pcm = tone(440.0, 44100, 44100);
    toneSample.sampleRate = 44100;
    toneSample.rootKey = 60;
    sendMaterial->samples.push_back(std::move(toneSample));
    const auto tailFor = [&](double sendLevel) {
      akseq::play::GcDspEngineConfig sendConfig;
      sendConfig.sampleRate = 44100;
      sendConfig.maxVoices = 8;
      sendConfig.material = sendMaterial;
      sendConfig.auxReverb = true;
      akseq::play::HubSchedule sendPlan;
      sendPlan.ticksPerQuarter = 48;
      sendPlan.lengthTicks = 96;
      sendPlan.tempoMap.push_back({.tick = 0, .bpm = 120.0});
      akseq::play::ScheduleTrack sendTrack;
      sendTrack.id = 1;
      sendTrack.controls.push_back({.tick = 0, .param = akseq::hub::HubLevelParam::ReverbSend, .value = sendLevel});
      akseq::play::ScheduleNote sendNote;
      sendNote.track = 1;
      sendNote.startTick = 0;
      sendNote.durationTicks = 48;
      sendNote.pitch = 60.0;
      sendNote.velocity = 1.0;
      sendNote.program = 0;
      sendNote.instrumentId = "gc:1:send-program";
      sendTrack.notes.push_back(sendNote);
      sendPlan.tracks.push_back(sendTrack);
      akseq::hub::HubInstrument sendInstrument;
      sendInstrument.id = "gc:1:send-program";
      sendInstrument.regions.push_back({.lowKey = 0, .highKey = 127, .sample = "gc:1:sine-send", .volume = 1.0});
      sendPlan.instruments.push_back(sendInstrument);
      akseq::hub::HubSample sendSampleInfo;
      sendSampleInfo.id = "gc:1:sine-send";
      sendSampleInfo.encoding = "gc_adpcm4";
      sendSampleInfo.sampleRate = 44100;
      sendSampleInfo.rootKey = 60;
      sendPlan.samples.push_back(sendSampleInfo);
      akseq::play::GcDspRenderer sendRenderer(sendConfig);
      std::string sendError;
      check(sendRenderer.configureFromPlan(sendPlan, &sendError), "the AUX send plan configures");
      std::vector<float> out(88200, 0.0f);
      std::vector<float> right(88200, 0.0f);
      sendRenderer.render(out.data(), right.data(), out.size());
      double sum = 0.0;
      for (std::size_t i = 44100; i < 48510; ++i) sum += static_cast<double>(out[i]) * out[i];
      return std::sqrt(sum / 4410.0);
    };
    const double mutedSend = tailFor(0.0);
    const double fullSend = tailFor(1.0);
    std::printf("      AUX send tails: send 0 = %.6f, send 1 = %.6f\n", mutedSend, fullSend);
    check(fullSend > 1e-5, "a track with a full source send produces a wet tail");
    check(mutedSend < fullSend * 0.1, "a track whose source send is 0 produces (almost) no wet tail");
  }

  bool reportNamesEnvelope = false;
  bool reportNamesReverb = false;
  for (const std::string& line : renderer.report()) {
    reportNamesEnvelope = reportNamesEnvelope || line.find("envelope") != std::string::npos;
    reportNamesReverb = reportNamesReverb || line.find("DRY") != std::string::npos ||
                        line.find("reverb") != std::string::npos || line.find("AUX") != std::string::npos;
  }
  check(reportNamesEnvelope && reportNamesReverb, "the engine's report names the envelope and the AUX effect");

  std::printf(failures == 0 ? "all checks passed\n" : "%d check(s) failed\n", failures);
  return failures == 0 ? 0 : 1;
}
