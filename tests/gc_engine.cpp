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

  bool reportNamesEnvelope = false;
  bool reportNamesReverb = false;
  for (const std::string& line : renderer.report()) {
    reportNamesEnvelope = reportNamesEnvelope || line.find("envelope") != std::string::npos;
    reportNamesReverb = reportNamesReverb || line.find("DRY") != std::string::npos ||
                        line.find("reverb") != std::string::npos;
  }
  check(reportNamesEnvelope && reportNamesReverb, "the engine's report names the envelope and reverb gaps");

  std::printf(failures == 0 ? "all checks passed\n" : "%d check(s) failed\n", failures);
  return failures == 0 ? 0 : 1;
}
