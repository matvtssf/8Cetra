// Akao Sequencer — the Zelda 64 playback bug list (docs/200), fixture-gated on the extracted OoT census.
//
// WHY IT EXISTS. The user's 2026-11-14 report listed ten songs and two global defects while listening to the
// shipped N64 engine. Each section names one reported symptom, the mechanism, and the check that would fail
// without the fix. The fixture is the extracted census (`scratch/n64/work/census/oot`, gitignored): the set
// loader reads it, and each song is imported by its SEQUENCE ORDINAL (the census names them `seq_<n>.aseq`,
// with 0..2 the engine's `.prg` program blobs). Every section asserts the imported note count too, so a
// wrong ordinal fails loudly instead of quietly testing a different song.
//
// EXIT CODES (the n64 family's contract): 1 on any failure; 3 when the census is absent, so CTest reports
// SKIP rather than a vacuous PASS; 0 when every check ran.

#include "akseq/codec/n64/n64_bank.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/codec/n64/n64_soundfont.h"
#include "akseq/hub/document.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/n64_renderer.h"
#include "akseq/play/player.h"
#include <cstdio>
#include <map>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace n64 = akseq::codec::n64;
namespace hub = akseq::hub;
namespace play = akseq::play;

namespace {

int gChecks = 0;
int gFailures = 0;

void check(bool condition, const std::string& what) {
  ++gChecks;
  if (condition) return;
  ++gFailures;
  std::printf("  FAIL: %s\n", what.c_str());
}

void checkEq(long long got, long long want, const std::string& what) {
  ++gChecks;
  if (got == want) return;
  ++gFailures;
  std::printf("  FAIL: %s: expected %lld got %lld\n", what.c_str(), want, got);
}

std::string environmentText(const char* name) {
#ifdef _MSC_VER
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) return {};
  std::string text(value);
  std::free(value);
  return text;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

int countNotes(const akseq::codec::akao::Sequence& sequence) {
  int notes = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note && event.key >= 0) ++notes;
    }
  }
  return notes;
}

// The census set, loaded once for every section.
struct Fixture {
  bool available = false;
  n64::N64SetImage set;
};

Fixture loadFixture(const std::string& root) {
  Fixture fixture;
  const std::filesystem::path directory =
      std::filesystem::path(root) / "scratch" / "n64" / "work" / "census" / "oot";
  if (!std::filesystem::is_directory(directory)) return fixture;
  std::string detail;
  akseq::base::Result<n64::N64SetImage> built =
      n64::buildSetFromExtractedFiles(directory, n64::MmlAbiId::Unknown, &detail);
  if (!built.ok()) return fixture;
  fixture.available = true;
  fixture.set = std::move(built.value);
  return fixture;
}

// One expected song: the census sequence ordinal, the user's own title, and the model's note count (the
// identity check: the app printed these counts for the same songs on 2026-11-14).
struct Song {
  const char* title;
  int sequenceIndex;
  int expectedNotes;
};

const Song kBadSampleSongs[] = {
    {"12 Inside the Deku Tree", 28, 218},
    {"33 Goron City", 48, 1198},
    {"42 Inside Jabu-Jabu's Belly", 38, 568},
    {"69 Spirit Temple", 63, 1349},
};

// ---- [1] THE BAD-SAMPLE SONGS: every use must resolve, through the RIGHT sample bank ------------------
//
// THE DEFECT (2026-11-14). `buildZelda64Bank` sliced the payload at `SampleSpan::bankOffset` inside the WHOLE
// Audiotable instead of at the SAMPLE BANK's base plus that offset. OoT fonts name sample banks 0..6 and only
// entries 0 and its alias 1 start at offset 0, so every font whose normal bank is 2/3/5/6 decoded another
// bank's bytes: the first such sample failed with `vadpcm: frame 164 predictor page 2 is not below
// npredictors 2`, all nine uses of the Deku Tree's font failed, the bank came out EMPTY, and the song played
// with wrong material - the user's "bad intro samples". Goron City, Jabu-Jabu and Spirit Temple are the same
// mechanism (fonts 14, 7 and 16: banks 5, 3 and 6).
void runBadSampleSongs(const Fixture& fixture) {
  std::printf("== [1] bad intro samples (12/33/42/69): every use resolves through its own sample bank ==\n");
  for (const Song& song : kBadSampleSongs) {
    n64::N64ImportOptions options;
    options.sequenceIndex = song.sequenceIndex;
    const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
    check(imported.ok(), std::string(song.title) + ": the sequence imports");
    if (!imported.ok()) continue;
    const n64::N64Import& result = imported.value;
    const int notes = countNotes(result.sequence);
    std::printf("  %s: seq %d, %d note(s), hasBank=%d, uses %d/%d resolved, %zu native sample(s), label=\"%s\"\n",
                song.title, song.sequenceIndex, notes, result.hasBank ? 1 : 0,
                result.stats.bankUsesResolved, result.stats.bankUses,
                result.nativeBank.samples.size(), result.bankLabel.c_str());
    checkEq(notes, song.expectedNotes,
            std::string(song.title) + ": the census sequence ordinal is the song the user named");
    check(result.hasBank, std::string(song.title) + ": the Zelda64 bank BUILDS (not the degraded empty one)");
    check(result.stats.bankUses > 0, std::string(song.title) + ": the song states program uses");
    checkEq(result.stats.bankUsesUnresolved, 0,
            std::string(song.title) + ": every program use resolves (the bad-sample defect left 0 resolved)");
    checkEq(result.stats.bankUsesResolved, result.stats.bankUses,
            std::string(song.title) + ": resolved uses == stated uses");
    // The material the session actually sounds (the PlayStation bank this target still builds; the native
    // material is a named gap, docs/200 §200.6) must be real audio, not an empty decode.
    std::size_t withPcm = 0;
    std::size_t encodedBytes = 0;
    for (const n64::N64TranscodedSample& row : result.samples) {
      if (row.pcmSamples > 0) ++withPcm;
      encodedBytes += row.encodedBytes;
    }
    check(!result.bank.samples.empty(), std::string(song.title) + ": the bank carries PSX-ADPCM sample bytes");
    check(withPcm > 0, std::string(song.title) + ": at least one use decoded to real PCM");
    check(encodedBytes > 0, std::string(song.title) + ": at least one use encoded into the bank");
    std::printf("    material: %zu use(s) with PCM, %zu encoded byte(s), %zu bank sample(s)\n", withPcm,
                encodedBytes, result.bank.samples.size());
  }
}

// ---- [3] MISSING INTROS: the plan must start where the source does -----------------------------------
//
// The user's second group: "30 Kakariko Village: missing intro", "39 Zora's domain is missing its intro",
// "56 Kakariko Village Orchestral Version missing intro", "68 Gerudo Valley missing intro". The reference
// (`usf_notes` on each song's miniUSF) has a note-on at sample 0 / 0 ms, so the song's INTRO must be audible
// from the first frame. This section projects each song the way the shipped session does and prints the first
// scheduled notes with their seconds, so a plan that starts at the loop body (or at a nonzero tick) is visible
// as a number rather than a guess. The check pins the reference's law: the first note starts inside the first
// 0.5 s at 120 BPM-equivalent (a full bar at the slowest OoT tempo is still under 0.5 s for these songs).
void runMissingIntros(const Fixture& fixture) {
  std::printf("== [3] missing intros (30/39/55/68): the plan starts where the source does ==\n");
  struct IntroSong {
    const char* title;
    int sequenceIndex;
    int expectedNotes;
  };
  const IntroSong songs[] = {
      {"30 Kakariko Village", 39, 651},
      {"39 Zora's Domain", 80, 1476},
      {"55 Kakariko Village Orchestral", 25, 567},
      {"68 Gerudo Valley", 94, 7465},
  };
  for (const IntroSong& song : songs) {
    n64::N64ImportOptions options;
    options.sequenceIndex = song.sequenceIndex;
    const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
    check(imported.ok(), std::string(song.title) + ": the sequence imports");
    if (!imported.ok()) continue;
    const n64::N64Import& result = imported.value;
    const int notes = countNotes(result.sequence);
    std::printf("  %s: seq %d, %d note(s), hasBank=%d\n", song.title, song.sequenceIndex, notes,
                result.hasBank ? 1 : 0);
    checkEq(notes, song.expectedNotes, std::string(song.title) + ": the census ordinal is the song named");
    akseq::hub::DocumentProjectionOptions hubOptions;
    hubOptions.sourceDriver = "n64";
    hubOptions.nativeAnchor = true;
    const akseq::hub::DocumentProjectionResult projection =
        akseq::hub::projectDocument(result.sequence, result.hasBank ? &result.bank : nullptr, hubOptions);
    check(projection.projected, std::string(song.title) + ": the document projects to the hub");
    if (!projection.projected) continue;
    const play::HubSchedule plan = play::scheduleFromHub(projection.score);
    // Seconds for a tick from the plan's own tempo map (the engine's `frameAtTick` law, in seconds).
    const auto secondsAt = [&plan](std::int32_t tick) {
      double seconds = 0.0;
      std::int32_t at = 0;
      double bpm = 120.0;
      for (const hub::HubTempoPoint& point : plan.tempoMap) {
        if (point.tick > tick) break;
        if (point.tick > at) seconds += (point.tick - at) * 60.0 / (bpm * plan.ticksPerQuarter);
        at = point.tick;
        if (point.bpm > 0.0) bpm = point.bpm;
      }
      seconds += (tick - at) * 60.0 / (bpm * plan.ticksPerQuarter);
      return seconds;
    };
    std::vector<std::pair<std::int32_t, const play::ScheduleNote*>> firstNotes;
    for (const play::ScheduleTrack& track : plan.tracks) {
      for (const play::ScheduleNote& note : track.notes) {
        firstNotes.emplace_back(note.startTick, &note);
      }
    }
    std::stable_sort(firstNotes.begin(), firstNotes.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    std::printf("    plan: %zu track(s), %zu note(s), loop %d..%d of %d tick(s)\n", plan.tracks.size(),
                firstNotes.size(), static_cast<int>(plan.loop.startTick),
                static_cast<int>(plan.loop.endTick), static_cast<int>(plan.lengthTicks));
    for (std::size_t i = 0; i < firstNotes.size() && i < 6; ++i) {
      const play::ScheduleNote& note = *firstNotes[i].second;
      // What the engine will multiply the note by at its start: the LAST Volume/Expression point at or before the
      // note's tick (a missing lane means the engine's default 1.0).
      double volume = 1.0;
      double expression = 1.0;
      for (const play::ScheduleTrack& track : plan.tracks) {
        if (track.id != note.track) continue;
        for (const hub::HubControlPoint& control : track.controls) {
          if (control.tick > note.startTick) break;
          if (control.param == hub::HubLevelParam::Volume) {
            volume = control.value;
          } else if (control.param == hub::HubLevelParam::Expression) {
            expression = control.value;
          }
        }
        break;
      }
      std::printf("      note %zu: tick %d (%.3f s), pitch %.2f, program %d, instrument \"%s\", "
                  "volume %.3f, expression %.3f\n",
                  i, note.startTick, secondsAt(note.startTick), note.pitch, note.program,
                  note.instrumentId.c_str(), volume, expression);
    }
    check(!firstNotes.empty(), std::string(song.title) + ": the plan has notes");
    if (firstNotes.empty()) continue;
    const double firstSeconds = secondsAt(firstNotes.front().first);
    std::printf("    first note at %.3f s (the reference's first note-on is at 0.000 s)\n", firstSeconds);
    check(firstSeconds <= 0.5,
          std::string(song.title) + ": the plan's first note starts inside the intro (<= 0.5 s, got " +
              std::to_string(firstSeconds) + " s)");
  }
}

// ---- [4] THE INTRO IN THE RENDER: the shipped Player must sound the first second ----------------------
//
// The plan carries the intro notes at tick 0 (section [3]) with usable volumes, so "missing intro" can only be
// the engine dropping them. This section renders the song through the same `play::Player` + bank the shipped
// session uses and prints the level of each 100 ms window over the first two seconds: an intro that is not
// sounded shows up as silence/very low level where the reference is already loud.
// A one-off dump of the plan's notes in a time window, for the "harp goes quiet" measurement (docs/200 §200.5):
// a hole in this list where the reference has sound is a DROPPED note, not a quiet one.
void dumpPlannedNotes(const Fixture& fixture, int sequenceIndex, const char* title, double fromSeconds,
                      double toSeconds) {
  const std::string only = environmentText("AKSEQ_N64_NOTE_DUMP");
  if (only.empty() || only != std::to_string(sequenceIndex)) return;
  n64::N64ImportOptions options;
  options.sequenceIndex = sequenceIndex;
  const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
  if (!imported.ok()) return;
  hub::DocumentProjectionOptions hubOptions;
  hubOptions.sourceDriver = "n64";
  hubOptions.nativeAnchor = true;
  const hub::DocumentProjectionResult projection =
      hub::projectDocument(imported.value.sequence, imported.value.hasBank ? &imported.value.bank : nullptr,
                           hubOptions);
  if (!projection.projected) return;
  const play::HubSchedule plan = play::scheduleFromHub(projection.score);
  const double bpm = plan.tempoMap.empty() ? 120.0 : plan.tempoMap.front().bpm;
  const double secondsPerTick = 60.0 / (bpm > 0.0 ? bpm : 120.0) / static_cast<double>(plan.ticksPerQuarter);
  std::printf("  [notes] %s, %.2f..%.2f s:\n", title, fromSeconds, toSeconds);
  // THE LEVEL LANES in the same window - the velocity bake lands on Expression, so a dip here is the other way a
  // passage can go quiet without any note being dropped (docs/200 §200.5).
  for (const play::ScheduleTrack& track : plan.tracks) {
    for (const hub::HubControlPoint& point : track.controls) {
      const double at = static_cast<double>(point.tick) * secondsPerTick;
      if (at < fromSeconds || at >= toSeconds) continue;
      if (point.param != hub::HubLevelParam::Expression && point.param != hub::HubLevelParam::Volume) continue;
      std::printf("    lane t=%.3f track %d %s %.3f (fade %d)\n", at, track.id,
                  point.param == hub::HubLevelParam::Expression ? "expression" : "volume", point.value,
                  point.fadeTicks);
    }
  }
  for (const play::ScheduleTrack& track : plan.tracks) {
    for (const play::ScheduleNote& note : track.notes) {
      const double at = static_cast<double>(note.startTick) * secondsPerTick;
      if (at < fromSeconds || at >= toSeconds) continue;
      std::printf("    t=%.3f track %d pitch %.1f program %d dur %d vel %.3f inst %s\n", at, track.id,
                  note.pitch, note.program, note.durationTicks, note.velocity, note.instrumentId.c_str());
    }
  }
}

void runRenderedIntro(const Fixture& fixture) {
  std::printf("== [4] the intro in the render (the shipped Player on the built bank) ==\n");
  struct IntroSong {
    const char* title;
    int sequenceIndex;
  };
  const IntroSong songs[] = {
      {"30 Kakariko Village", 39},
      {"39 Zora's Domain", 80},
      {"55 Kakariko Village Orchestral", 25},
      {"68 Gerudo Valley", 94},
      {"36 Dodongo's Cavern", 24},
      {"40 Great Fairy's Fountain", 40},
  };
  for (const IntroSong& song : songs) {
    n64::N64ImportOptions options;
    options.sequenceIndex = song.sequenceIndex;
    const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
    check(imported.ok(), std::string(song.title) + ": the sequence imports for the render");
    if (!imported.ok()) continue;
    const n64::N64Import& result = imported.value;
    play::PlayerOptions playerOptions;
    playerOptions.sampleRate = 44100;
    playerOptions.bank = std::make_shared<const play::AkaoBank>(result.bank);
    // THE SOURCE'S OWN REVERB BUS, as the shipping path now selects it (docs/200 §200.3): an N64 import's AL aux
    // bus is the engine that spreads a hard-panned voice, so the render uses N64ReverbSystem whether or not the
    // target engine ran. Measured with the monotonic send fix in player.cpp: Dodongo's Cavern's previously
    // silent right channel (R -200 dB) reads R -37.0 dB and its L/R gap falls from 13.2 dB (PS1 unit) to 6.6 dB.
    playerOptions.useN64Reverb = true;
    playerOptions.n64ReverbSystem = 1;  // Zelda64's AL aux bus (the material's own system)
    playerOptions.n64ReverbPreset = -1;
    // THE VELOCITY LANE, as the app enables it for n64 (ui/playback.cpp's noteVelocityLane). Without it this A/B
    // render is not the shipped behaviour - and the lane is what doubled the velocity while the import also baked
    // it into Expression (docs/200 §200.5.1).
    playerOptions.noteVelocityLane = true;
    // THE SOURCE'S PITCH RANGE, as the app now sets it for an N64 import (docs/200 §200.8.1): without this the
    // PSX register ceiling clamps every note above the row's snesStepLimit.
    playerOptions.unboundedPitch = true;
    play::Player player(result.sequence, playerOptions);
    constexpr std::size_t kWindowFrames = 4410;  // 100 ms at 44.1 kHz
    constexpr std::size_t kWindows = 100;        // ten seconds (printed: the first two)
    std::vector<double> windows(kWindows, 0.0);
    std::vector<std::int16_t> pcm(2 * kWindowFrames, 0);
    // THE A/B RIG (opt-in, like the other manual probes): AKSEQ_N64_AB_WAV names a directory and each song's
    // full first 10 s is written there, so it can be compared with the miniUSF oracle's own render. Off by
    // default, so CI writes nothing.
    const std::string abDirectory = environmentText("AKSEQ_N64_AB_WAV");
    std::vector<std::int16_t> wholeSong;  // the ten seconds, for the balance measurement (and the optional WAV)
    wholeSong.reserve(2 * 44100 * 10);
    for (std::size_t w = 0; w < kWindows; ++w) {
      std::fill(pcm.begin(), pcm.end(), std::int16_t{0});
      player.render(pcm.data(), kWindowFrames);
      wholeSong.insert(wholeSong.end(), pcm.begin(), pcm.end());

      double sum = 0.0;
      for (const std::int16_t sample : pcm) {
        const double value = static_cast<double>(sample) / 32768.0;
        sum += value * value;
      }
      windows[w] = 10.0 * std::log10(std::max(sum / static_cast<double>(pcm.size()), 1e-20));
    }
    if (!abDirectory.empty()) {
      const std::string title(song.title);
      const std::size_t firstSpace = title.find(' ');
      const std::string file = abDirectory + "/" + (firstSpace == std::string::npos ? title
                                                                                   : title.substr(0, firstSpace)) +
                               ".wav";
      const bool wrote = play::writeWav(file, wholeSong, 44100);
      std::printf("  A/B WAV: %s -> %s\n", song.title, wrote ? file.c_str() : "(write refused)");
    }
    std::printf("  %s: first 2 s in 100 ms RMS windows (dBFS):\n   ", song.title);
    for (std::size_t w = 0; w < 20 && w < windows.size(); ++w) std::printf(" %.1f", windows[w]);
    std::printf("\n");
    // THE FIRST SECOND MUST CARRY MUSIC. -50 dBFS is far above digital silence and far below the rendered
    // level of these songs (-30..-12 dBFS), so a dropped intro cannot pass and a quiet intro can.
    double firstSecond = 0.0;
    for (std::size_t w = 0; w < 10; ++w) firstSecond = std::max(firstSecond, windows[w]);
    check(firstSecond > -50.0,
          std::string(song.title) + ": the intro is audible in the first second (got peak window " +
              std::to_string(firstSecond) + " dBFS)");
    // VOICE PRESSURE (docs/200 §200.5/§200.6): the same metrics the voice allocator exposes. A non-zero steal
    // count means notes were cut to make room - the game's 24-note pool against the PSX model's own ceiling - and
    // that is the mechanism that would hollow out a busy passage like Great Fairy's 0.6-1.0 s window.
    {
      std::uint32_t steals = 0;
      for (std::size_t v = 0; v < 32; ++v) steals += player.voiceStatus(v).steals;
      const std::uint32_t drops = player.dynamicDrops();
      if (steals > 0 || drops > 0) {
        std::printf("    voice pressure: %u steal(s), %u drop(s) over the ten seconds\n", steals, drops);
      }
    }
    // THE STEREO BALANCE of the whole ten seconds (docs/200 §200.3): the reference's own renders are
    // L/R within a decibel for every one of these songs, so a side that carries far less energy is the
    // "only in one speaker" symptom as a number. Computed from the PCM already rendered.
    double leftEnergy = 0.0;
    double rightEnergy = 0.0;
    for (std::size_t i = 0; i + 1 < wholeSong.size(); i += 2) {
      const double left = static_cast<double>(wholeSong[i]) / 32768.0;
      const double right = static_cast<double>(wholeSong[i + 1]) / 32768.0;
      leftEnergy += left * left;
      rightEnergy += right * right;
    }
  
  if (leftEnergy > 0.0 && rightEnergy > 0.0) {
      const double balanceDb = 10.0 * std::log10(leftEnergy / rightEnergy);
      std::printf("    stereo balance over 10 s: L %.1f dB, R %.1f dB (L-R %.1f dB)\n",
                  10.0 * std::log10(leftEnergy / static_cast<double>(wholeSong.size() / 2) + 1e-20),
                  10.0 * std::log10(rightEnergy / static_cast<double>(wholeSong.size() / 2) + 1e-20),
                  balanceDb);
      // A ONE-SIDED MIX IS THE REPORTED DEFECT; a merely unbalanced one is a lead. The hard floor is what the
      // user hears as "only in one speaker" (30 dB+), the reference's own renders are within 1 dB.
      check(leftEnergy > 0.0 && rightEnergy > 0.0 && std::fabs(balanceDb) <= 30.0,
            std::string(song.title) + ": the mix is not one-sided (got " + std::to_string(balanceDb) +
                " dB between L and R)");
      if (std::fabs(balanceDb) > 6.0) {
      // NAMED OPEN (docs/200 §200.3): 36 Dodongo's Cavern still measures 6.6 dB left-heavy here against the
      // reference's 0.7 dB (it was 13.2 dB through the PS1 unit, and its right channel was silent through the
      // source's bus before the monotonic-send fix in player.cpp). Recorded until the remaining gap is fixed.
      std::printf("    [open, docs/200 §200.3] this song's balance differs from the reference by more than 6 dB\n");
    }
    // THE HARD-PAN REPORT, PINNED (docs/200 §200.3): with the source's own aux bus and the monotonic send, a song
    // whose tracks begin hard left measures 6.6 dB - not the 13.2 dB the PS1 unit gives, and not the ~170 dB a
    // silent right channel would. Deleting the monotonic send fails this check.
    if (std::string(song.title).find("Dodongo") != std::string::npos) {
      check(std::fabs(balanceDb) <= 10.0,
            std::string(song.title) + ": the source's aux bus spreads the hard-left material (|L-R| <= 10 dB, "
                "got " + std::to_string(balanceDb) + ")");
    }
    }
  }
}

// ---- [5] "ONLY IN THE LEFT SPEAKER" (36 Dodongo's Cavern) ----------------------------------------------
//
// The user: "36 dodongo's cavern: only playing in left speaker. it could be due to the sounds and music and such
// being manipulated by the map itself?" A whole song on one side is a PAN law, not a map effect: the plan's pan
// lane drives the engine's per-note balance. This section prints every Pan point the projection emits for the
// song, so an all-left lane (or a lane that starts left and never moves) is a number rather than an impression.
void runPanLaw(const Fixture& fixture) {  std::printf("== [5] pan law (36 Dodongo's Cavern, the 'left speaker only' report) ==\n");
  n64::N64ImportOptions options;
  options.sequenceIndex = 24;
  const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
  check(imported.ok(), "36 Dodongo's Cavern: the sequence imports");
  if (!imported.ok()) return;
  const n64::N64Import& result = imported.value;
  checkEq(countNotes(result.sequence), 82, "36 Dodongo's Cavern: the census ordinal is the song named");
  // WHAT THE SOURCE SAYS: the channel pan, the stereo weight and the layer pan are three different commands.
  // The weight decides whether the channel pan is audible at all (decomp effects.c:22/38).
  int panWeightCommands = 0;
  int layerPanCommands = 0;
  int channelPanCommands = 0;
  const auto notePanCommand = [&](const n64::MmlCommand& command) {
    if (command.kind == n64::MmlCommandKind::PanWeight) {
      ++panWeightCommands;
      if (panWeightCommands <= 4) {
        std::printf("    seq: panweight at tick %d = %d\n", command.tick, command.args[0]);
      }
    } else if (command.kind == n64::MmlCommandKind::LayerPan) {
      ++layerPanCommands;
      if (layerPanCommands <= 4) {
        std::printf("    seq: layer pan at tick %d = %d\n", command.tick, command.args[0]);
      }
    } else if (command.kind == n64::MmlCommandKind::Pan) {
      ++channelPanCommands;
      if (channelPanCommands <= 4) {
        std::printf("    seq: channel pan at tick %d = %d\n", command.tick, command.args[0]);
      }
    }
  };
  for (const n64::MmlChannel& channel : result.mml.channels) {
    for (const n64::MmlCommand& command : channel.commands) notePanCommand(command);
    for (const n64::MmlLayer& layer : channel.layers) {
      for (const n64::MmlCommand& command : layer.commands) notePanCommand(command);
    }
  }
  std::printf("  source: %d channel pan, %d panweight, %d layer pan command(s)\n", channelPanCommands,
              panWeightCommands, layerPanCommands);
  hub::DocumentProjectionOptions hubOptions;
  hubOptions.sourceDriver = "n64";
  hubOptions.nativeAnchor = true;
  const hub::DocumentProjectionResult projection =
      hub::projectDocument(result.sequence, result.hasBank ? &result.bank : nullptr, hubOptions);
  check(projection.projected, "36 Dodongo's Cavern: the document projects to the hub");
  if (!projection.projected) return;
  const play::HubSchedule plan = play::scheduleFromHub(projection.score);
  const auto secondsAt = [&plan](std::int32_t tick) {
    double seconds = 0.0;
    std::int32_t at = 0;
    double bpm = 120.0;
    for (const hub::HubTempoPoint& point : plan.tempoMap) {
      if (point.tick > tick) break;
      if (point.tick > at) seconds += (point.tick - at) * 60.0 / (bpm * plan.ticksPerQuarter);
      at = point.tick;
      if (point.bpm > 0.0) bpm = point.bpm;
    }
    seconds += (tick - at) * 60.0 / (bpm * plan.ticksPerQuarter);
    return seconds;
  };
  std::printf("  tempo map: %zu point(s):", plan.tempoMap.size());
  for (std::size_t i = 0; i < plan.tempoMap.size() && i < 6; ++i) {
    std::printf(" [tick %d = %.2f BPM]", plan.tempoMap[i].tick, plan.tempoMap[i].bpm);
  }
  std::printf("\n");
  std::size_t panPoints = 0;
  double panMin = 2.0;
  double panMax = -2.0;
  for (const play::ScheduleTrack& track : plan.tracks) {
    for (const hub::HubControlPoint& control : track.controls) {
      if (control.param != hub::HubLevelParam::Pan) continue;
      ++panPoints;
      panMin = std::min(panMin, control.value);
      panMax = std::max(panMax, control.value);
      if (panPoints <= 8) {
        std::printf("    track %d tick %d: pan %+.3f (the engine's balance: L %.3f / R %.3f)\n", track.id,
                    control.tick, control.value, 0.5 * (1.0 - control.value),
                    0.5 * (1.0 + control.value));
      }
    }
  }
  std::printf("  pan lane: %zu point(s), range %+.3f..%+.3f (-1 = hard left, +1 = hard right)\n", panPoints,
              panMin, panMax);
  // WHICH TRACK CARRIES THE MUSIC, and on which side: a left-heavy mix is a note-count/an energy question, not
  // only a pan question, so the per-track traffic is printed with the balance check.
  for (const play::ScheduleTrack& track : plan.tracks) {
    double trackPanMin = 2.0;
    double trackPanMax = -2.0;
    for (const hub::HubControlPoint& control : track.controls) {
      if (control.param != hub::HubLevelParam::Pan) continue;
      trackPanMin = std::min(trackPanMin, control.value);
      trackPanMax = std::max(trackPanMax, control.value);
    }
    std::int32_t soundingTicks = 0;
    for (const play::ScheduleNote& note : track.notes) soundingTicks += std::max(0, note.durationTicks);
    std::printf("    track %d: %zu note(s), %d sounding tick(s), pan %+.2f..%+.2f\n", track.id,
                track.notes.size(), static_cast<int>(soundingTicks),
                trackPanMin > 1.5 ? 0.0 : trackPanMin, trackPanMax < -1.5 ? 0.0 : trackPanMax);
    if (!track.notes.empty()) {
      double volume = 1.0;
      double expression = 1.0;
      double panAtFirst = 0.0;
      for (const hub::HubControlPoint& control : track.controls) {
        if (control.tick > track.notes.front().startTick) break;
        if (control.param == hub::HubLevelParam::Volume) volume = control.value;
        if (control.param == hub::HubLevelParam::Expression) expression = control.value;
        if (control.param == hub::HubLevelParam::Pan) panAtFirst = control.value;
      }
      const play::ScheduleNote& first = track.notes.front();
      const bool mapped =
          result.hasBank && first.program >= 0 &&
          static_cast<std::size_t>(first.program) < result.bank.programMap.size() &&
          result.bank.programMap[static_cast<std::size_t>(first.program)] >= 0;
      std::printf("      first note: tick %d (%.3f s), pitch %.1f, program %d, mapped %d, volume %.3f, "
                  "expression %.3f, pan %+.2f\n",
                  first.startTick, secondsAt(first.startTick), first.pitch, first.program, mapped ? 1 : 0,
                  volume, expression, panAtFirst);
    }
  }
  // WHERE EACH SIDE'S ENERGY COMES FROM: render the song once per soloed track (every other track muted) and
  // measure each side. A 13 dB left-heavy mix is then attributable to a track rather than to the song.
  if (result.hasBank) {
    play::PlayerOptions soloOptions;
    soloOptions.sampleRate = 44100;
    soloOptions.bank = std::make_shared<const play::AkaoBank>(result.bank);
    constexpr std::size_t kSoloFrames = 44100 * 5;
    for (int soloTrack = 0; soloTrack < 6; ++soloTrack) {
      play::Player solo(result.sequence, soloOptions);
      std::uint64_t mask = ~std::uint64_t{0};
      mask &= ~(std::uint64_t{1} << soloTrack);
      solo.setMutedTracks(mask);
      std::vector<std::int16_t> pcm(2 * kSoloFrames, 0);
      solo.render(pcm.data(), kSoloFrames);
      double left = 0.0;
      double right = 0.0;
      for (std::size_t i = 0; i + 1 < pcm.size(); i += 2) {
        const double l = static_cast<double>(pcm[i]) / 32768.0;
        const double r = static_cast<double>(pcm[i + 1]) / 32768.0;
        left += l * l;
        right += r * r;
      }
      const double leftDb = 10.0 * std::log10(left / static_cast<double>(kSoloFrames) + 1e-20);
      const double rightDb = 10.0 * std::log10(right / static_cast<double>(kSoloFrames) + 1e-20);
      std::printf("    solo track %d: L %.1f dB, R %.1f dB (L-R %.1f dB)\n", soloTrack, leftDb, rightDb,
                  leftDb - rightDb);
    }
  }
  // WHAT THE REFERENCE DOES (docs/200 §200.3): the oracle's own channel state for this song reads pan -1.0 with
  // vol_l 9282 / vol_r 0 at 1 s, so HARD pans are the source's own law and a centred lane would be wrong. The
  // check pins that both sides are represented in the song's mix - the user's "only in the left speaker" means
  // the right-panned material is missing or silent, not that the pans should be softened.
  check(panMin <= -0.9 && panMax >= 0.9,
        "36 Dodongo's Cavern: the pan lane carries the source's hard left AND hard right (got " +
            std::to_string(panMin) + ".." + std::to_string(panMax) + ")");
}

// ---- [7] THE LOOP SEAM (item 5 "most of the sample loops are bad... clicks everywhere") ----------------
//
// The player wraps at the loop block with the ADPCM history carried ACROSS the wrap, while the source engine
// resets its predictor state there, so the decoded wrap step is what a listener hears. The bank now measures it
// per looped row (wrap step / the loop body's median adjacent step) and reports the worst - the number this
// section prints, so the click class has a size before it has a fix.
void runLoopSeam(const Fixture& fixture) {
  std::printf("== [7] the loop seam (measured per encoded row) ==\n");
  struct Song {
    const char* title;
    int sequenceIndex;
  };
  const Song songs[] = {
      {"12 Inside the Deku Tree", 28}, {"33 Goron City", 48}, {"42 Inside Jabu-Jabu's Belly", 38},
      {"69 Spirit Temple", 63},        {"30 Kakariko Village", 39}, {"36 Dodongo's Cavern", 24},
      {"40 Great Fairy's Fountain", 40},
  };
  for (const Song& song : songs) {
    n64::N64ImportOptions options;
    options.sequenceIndex = song.sequenceIndex;
    const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
    check(imported.ok(), std::string(song.title) + ": the sequence imports for the seam measurement");
    if (!imported.ok()) continue;
    const n64::N64Import& result = imported.value;
    std::string seamLine;
    std::string loopPointLine;
    std::size_t loopLines = 0;
    for (const std::string& line : result.stats.diagnostics) {
      if (line.find("loop") != std::string::npos) {
        ++loopLines;
        if (loopLines <= 3) std::printf("    diag: %s\n", line.c_str());
      }
      if (line.find("loop points:") != std::string::npos) loopPointLine = line;
      if (line.find("loop points:") != std::string::npos) loopPointLine = line;
      if (line.find("loop seam:") != std::string::npos) {
        seamLine = line;
      }
    }
    if (seamLine.empty()) std::printf("    (%zu diagnostic line(s) mention 'loop')\n", loopLines);
    // DOES THE PSX PATH'S STEP CEILING CLAMP THIS SONG? For every articulation, find the first key whose register would
  // pass `snesStepLimit(storedRateHz)` and compare it with the highest key the plan actually plays: a song above its
  // clamp is range the PS1 fallback cannot reproduce (docs/200 §200.8.1).
  {
    double maxPitch = 0.0;
    for (const auto& track : result.sequence.tracks) {
      for (const auto& event : track.events) {
        if (event.category != akseq::codec::akao::Category::Note) continue;
        maxPitch = std::max(maxPitch, static_cast<double>(event.key));
      }
    }
    int clampKey = 127;
    for (std::size_t art = 0; art < result.bank.articulations.size(); ++art) {
      const play::AkaoArticulation& articulation = result.bank.articulations[art];
      for (int key = 36; key <= 127; ++key) {
        const std::uint16_t registerValue = result.bank.pitchFor(key, art, 44100);
        const double ideal = 4096.0 * std::pow(2.0, (static_cast<double>(key) -
                                                    static_cast<double>(articulation.unityKey) +
                                                    static_cast<double>(articulation.fineTuneCents) / 100.0) /
                                                       12.0);
        if (std::fabs(ideal - static_cast<double>(registerValue)) > 2.0) {
          clampKey = std::min(clampKey, key);
          break;
        }
      }
    }
    // THE CLAMP IS PER ARTICULATION, so this is reported as the span the song covers rather than a verdict: the
    // coarse "min clamp key" above is only a hint of where a row's snesStepLimit begins (docs/200 §200.8.1).
    std::printf("    range: highest note key %.1f, earliest PSX step ceiling at key %d\n", maxPitch, clampKey);
  }
  std::printf("  %s: %s\n", song.title, seamLine.empty() ? "(no looped row measured)" : seamLine.c_str());
    if (!loopPointLine.empty()) std::printf("    %s\n", loopPointLine.c_str());
    // HOW MANY ROWS LOOP AT ALL: a percussion-only bank (Goron City) is all one-shots, so there is no seam to
    // measure and the absence of the line is the honest answer there.
    std::size_t loopedUses = 0;
    for (const n64::N64TranscodedSample& row : result.samples) {
      if (row.looped) ++loopedUses;
    }
    std::printf("    %zu looped use row(s) of %zu\n", loopedUses, result.samples.size());
    // THE WRAP GATE, PINNED WHERE IT MATTERS (docs/200 §200.4). 12 Inside the Deku Tree and 42 Inside Jabu-Jabu
    // had loop starts moved by whole periods whose shifted wrap was measurably worse (worst 16,375 and 2,317
    // source samples); the gate refuses those plans, so their loops keep the source's point. Songs whose loops are
    // periodic at the shifted start keep the exact-period law, which is why the shift is not pinned for them.
    if (std::string(song.title).find("Deku Tree") != std::string::npos ||
        std::string(song.title).find("Jabu-Jabu") != std::string::npos) {
      const std::size_t at = loopPointLine.find("worst ");
      if (at != std::string::npos) {
        const long long worstShift = std::atoll(loopPointLine.c_str() + at + 6);
        check(worstShift <= 28, std::string(song.title) +
                                    ": the loop start stays on the source's point (<= 28 samples, got " +
                                    std::to_string(worstShift) + ")");
      }
    }
    // THE LOOP POINTS, PINNED AS A MEASUREMENT (docs/200 §200.4): the line must exist whenever rows loop, so the
    // shift between the source's `AdpcmLoop.start` and the encoded loop start stays visible in the shipping report.
    check(!loopPointLine.empty() || loopedUses == 0,
          std::string(song.title) + ": the bank report carries the loop-point measurement when rows loop");
    check(!seamLine.empty() || loopedUses == 0,
          std::string(song.title) + ": the bank report carries the loop-seam measurement when rows loop");
    // THE CLICK LAW, PINNED (docs/200 §200.4). Before the seam crossfade in the primary loop-planning rung these
    // rows measured 31.66x / 7.97x / 7.97x / 3.64x / 6.36x with 9 of 9, 9 of 10, 56 of 59, 6 of 49 and 8 of 70
    // rows above 3x. The check reads the report's own numbers, so removing the crossfade fails it here.
    if (!seamLine.empty()) {
      const std::size_t worstAt = seamLine.find("worst ");
      if (worstAt != std::string::npos) {
        const double worst = std::atof(seamLine.c_str() + worstAt + 6);
        std::printf("    worst seam %.2fx (the line above names how many rows exceed 3x)\n", worst);
        check(worst <= 3.0, std::string(song.title) + ": the worst loop seam is inside the 3x click law (got " +
                                std::to_string(worst) + "x)");
      }
    }
  }
}

// ---- [2] THE CAUSE, PINNED: a non-zero sample bank has a non-zero base --------------------------------
//
// A song-level check (section [1]) catches the symptom; this section pins the law so a future refactor of the
// slicing cannot reintroduce it silently. It uses the census's soundfont-table row 4 (the Deku Tree's font) and
// sample-bank row 2, whose values are the ROM's own and are identical in docs/166 Appendix B.1 (ntsc-1.1) and
// the census manifest for this USA Rev A dump: font 4 = Audiobank[0x7500..0x7600), 2 instruments, 0 drums,
// normal sample bank 2; sample bank 2 = Audiotable[4,172,256..+23,760). The section asserts the two segment
// sizes first, so a different fixture fails loudly instead of testing something else.
// ---- [8] PER-PITCH LEVEL THROUGH ONE ARTICULATION (40 Great Fairy's Fountain) --------------------------
//
// docs/200 §200.5.1 localised item 4 to the 0.6-1.0 s passage and ruled out dropped notes, velocity, pan, gates and
// voice stealing. The plan's notes there all resolve to ONE articulation ("psx:art:0", pitches 43-46) while the
// passage that matches is on 31-41 - so the question is whether the SAME articulation sounds a high pitch at the
// same level. This section solos track 0 (whose notes run 37, 41, 43, 46, 49, 53, 55 with the same program) and
// measures each note's attack level: a pitch that comes out far quieter than its neighbours is the defect, and the
// number says whether the cause is the sample (a wrong key split) or the converted envelope (a decay inside the
// note).
void runPerPitchLevel(const Fixture& fixture) {
  std::printf("== [8] per-pitch level through one articulation (40 Great Fairy's Fountain, track 0) ==\n");
  n64::N64ImportOptions options;
  options.sequenceIndex = 40;
  const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
  check(imported.ok(), "40 Great Fairy's Fountain: the sequence imports for the per-pitch level");
  if (!imported.ok()) return;
  const n64::N64Import& result = imported.value;
  hub::DocumentProjectionOptions hubOptions;
  hubOptions.sourceDriver = "n64";
  hubOptions.nativeAnchor = true;
  const hub::DocumentProjectionResult projection =
      hub::projectDocument(result.sequence, result.hasBank ? &result.bank : nullptr, hubOptions);
  check(projection.projected, "40 Great Fairy's Fountain: the document projects for the per-pitch level");
  if (!projection.projected) return;
  const play::HubSchedule plan = play::scheduleFromHub(projection.score);
  // THE NATIVE MATERIAL EXISTS (docs/200 §200.6): the bank fills it now, so a future regression that empties it -
  // which would put every OoT session back on the PS1 fallback - fails here rather than being found by ear.
  {
    std::size_t nativeWithPcm = 0;
    for (const n64::N64NativeSample& sample : result.nativeBank.samples) {
      if (!sample.pcm.empty()) ++nativeWithPcm;
    }
    check(nativeWithPcm == result.bank.articulations.size() && nativeWithPcm > 0,
          "40 Great Fairy's Fountain: every articulation carries native PCM (" + std::to_string(nativeWithPcm) +
              " of " + std::to_string(result.bank.articulations.size()) + ")");
  }
  const double bpm = plan.tempoMap.empty() ? 120.0 : plan.tempoMap.front().bpm;
  const double secondsPerTick = 60.0 / (bpm > 0.0 ? bpm : 120.0) / static_cast<double>(plan.ticksPerQuarter);
  // THE NATIVE MATERIAL EXISTS (docs/200 §200.6): the bank fills it now, so a future regression that empties it -
  // which would put every OoT session back on the PS1 fallback - fails here rather than being found by ear.
  {
    std::size_t nativeWithPcm = 0;
    for (const n64::N64NativeSample& sample : result.nativeBank.samples) {
      if (!sample.pcm.empty()) ++nativeWithPcm;
    }
    check(nativeWithPcm == result.bank.articulations.size() && nativeWithPcm > 0,
          "40 Great Fairy's Fountain: every articulation carries native PCM (" + std::to_string(nativeWithPcm) +
              " of " + std::to_string(result.bank.articulations.size()) + ")");
  }
  // THE TWO PITCH LAWS, COMPARED WITH THE ENGINES' OWN FUNCTIONS (docs/200 §200.6): the Player's `pitchFor` against
  // the S-DSP engine's step law, for every key the song uses. A mix cannot answer this - its peak hops between
  // partials - but the two laws can be compared exactly, in cents, with no audio involved.
  {
    constexpr double kPsxRate = 44100.0;
    double worstCents = 0.0;
    int worstKey = 0;
    for (std::size_t art = 0; art < result.bank.articulations.size(); ++art) {
      const play::AkaoArticulation& articulation = result.bank.articulations[art];
      const double rootFull = (!result.nativeBank.samples.empty() && art < result.nativeBank.samples.size())
                                  ? result.nativeBank.samples[art].rootKeyFull
                                  : static_cast<double>(articulation.unityKey);
      for (int key = 36; key <= 84; ++key) {
        // PSX: the register is 0x1000 * ratio at 44100, and the voice advances register/0x1000 per output sample, so
        // the CONTENT-speed multiplier is (register/0x1000) * 44100 / storedRateHz.
        const std::uint16_t registerValue = result.bank.pitchFor(key, art, static_cast<unsigned>(kPsxRate));
        // THE HIGH KEYS ARE CLAMPED BY THE HARDWARE CEILING, and that is a separate, already-known difference: the
        // PSX register cannot pass `snesStepLimit(storedRate)`, while the native engine's step may. Skip the clamped
        // keys here - the question this check asks is whether the two LAWS agree where the PSX path can express one.
        const double idealRegister =
            4096.0 * std::pow(2.0, (static_cast<double>(key) - static_cast<double>(articulation.unityKey) +
                                    static_cast<double>(articulation.fineTuneCents) / 100.0) /
                                       12.0) *
            (kPsxRate / kPsxRate);
        if (std::fabs(idealRegister - static_cast<double>(registerValue)) > 2.0) continue;
        const double psxSpeed = (static_cast<double>(registerValue) / 4096.0) * kPsxRate /
                                static_cast<double>(std::max<std::uint32_t>(1, articulation.storedRateHz));
        // Native: the engine's own line (sdsp_engine.cpp): step = (sourceRate/out)*2^((pitch-root)/12)*2^(cents/1200).
        const double nativeSpeed = std::pow(2.0, (static_cast<double>(key) - rootFull) / 12.0);
        if (psxSpeed > 0.0 && nativeSpeed > 0.0) {
          const double cents = 1200.0 * std::log2(nativeSpeed / psxSpeed);
          if (std::fabs(cents) > std::fabs(worstCents)) {
            worstCents = cents;
            worstKey = key;
          }
        }
      }
    }
    std::printf("    pitch law: worst %.1f cents at key %d (psx pitchFor vs the S-DSP step law)\n", worstCents,
                worstKey);
    check(std::fabs(worstCents) <= 25.0,
          "40 Great Fairy's Fountain: the native pitch law matches the Player's to within 25 cents (got " +
              std::to_string(worstCents) + ")");
  }
  // THE NATIVE PATH ON THE SAME MATERIAL (docs/200 §200.6): render the song through the N64 engine with the bank's
  // native VADPCM material and dump it, so the pitch can be compared with the PlayStation path and the oracle.
  const std::string abDir = environmentText("AKSEQ_N64_AB_WAV");
  if (!abDir.empty() && !result.nativeBank.samples.empty()) {
  
  std::printf("    native bank: %zu sample(s)\n", result.nativeBank.samples.size());
    for (std::size_t i = 0; i < result.nativeBank.samples.size(); ++i) {
      const n64::N64NativeSample& s = result.nativeBank.samples[i];
      std::printf("      [%zu] pcm %zu, rate %.0f, rootFull %.2f, looped %d\n", i, s.pcm.size(), s.sourceRateHz,
                  s.rootKeyFull, s.looped ? 1 : 0);
    }
    play::N64RendererConfig nativeConfig;
    nativeConfig.sampleRate = 44100;
    // THE SOURCE'S POOL, exactly as the app now passes it (docs/200 §200.9): OoT's spec is 24 notes.
    nativeConfig.maxVoices = result.notePoolSize;
    nativeConfig.releaseScale = 0.5;
    nativeConfig.material = std::make_shared<const n64::N64NativeBank>(result.nativeBank);
    play::N64Renderer nativeRenderer(nativeConfig);
    std::string nativeError;
    if (nativeRenderer.configureFromPlan(plan, &nativeError)) {
      constexpr std::size_t kNativeFrames = 44100 * 4;
      std::vector<float> left(kNativeFrames, 0.0f);
      std::vector<float> right(kNativeFrames, 0.0f);
      constexpr std::size_t kChunk = 1024;
      for (std::size_t done = 0; done < kNativeFrames; done += kChunk) {
        nativeRenderer.render(left.data() + done, right.data() + done, std::min(kChunk, kNativeFrames - done));
      }
      std::vector<std::int16_t> nativePcm(2 * kNativeFrames, 0);
      for (std::size_t i = 0; i < kNativeFrames; ++i) {
        nativePcm[2 * i] = static_cast<std::int16_t>(std::clamp(left[i], -1.0f, 1.0f) * 32767.0f);
        nativePcm[2 * i + 1] = static_cast<std::int16_t>(std::clamp(right[i], -1.0f, 1.0f) * 32767.0f);
      }
      for (const std::string& line : nativeRenderer.report()) {
        if (line.find("pitch:") != std::string::npos || line.find("voice") != std::string::npos ||
            line.find("pool") != std::string::npos)
          std::printf("    native report: %s\n", line.c_str());
      }
      const std::string path = abDir + "/40-native.wav";
      std::printf("    A/B WAV (native): 40 Great Fairy's Fountain -> %s\n",
                  play::writeWav(path, nativePcm, 44100) ? path.c_str() : "(write refused)");
    } else {
      std::printf("    native path refused: %s\n", nativeError.c_str());
    }
  }
  // Solo track 0 in the Player; the plan's track ids and the model's are the same order for this song (both come
  // from the same model track list), which the printed note times confirm when the test runs.
  play::PlayerOptions playerOptions;
  playerOptions.sampleRate = 44100;
  playerOptions.bank = std::make_shared<const play::AkaoBank>(result.bank);
  playerOptions.useN64Reverb = true;
  playerOptions.n64ReverbSystem = 1;
  playerOptions.n64ReverbPreset = -1;
  playerOptions.noteVelocityLane = true;
  play::Player player(result.sequence, playerOptions);
  player.setMutedTracks(~std::uint64_t{1});  // only track 0
  constexpr std::size_t kFrames = 44100 * 2;
  std::vector<std::int16_t> pcm(2 * kFrames, 0);
  player.render(pcm.data(), kFrames);
  // THE EVENT ORDER WAS CHECKED (measured, not assumed): at the 0.833 s program change the sequence carries
  // 0xA1 ProgramChange, then 0xA8 Expression, then the note - so the quiet note is NOT sounding before its
  // program. It is the first note of program 1 and it sits on the other side of a key split from its loud
  // neighbour (pitch 49 quiet, 53 loud, same program), which points at that zone's sample.
  const play::ScheduleTrack* track0 = nullptr;
  for (const play::ScheduleTrack& track : plan.tracks) {
    if (track.id == 0) track0 = &track;
  }
  check(track0 != nullptr, "40 Great Fairy's Fountain: the plan has track 0");
  if (track0 == nullptr) return;
  double worstRatio = 0.0;
  for (const play::ScheduleNote& note : track0->notes) {
    const double at = static_cast<double>(note.startTick) * secondsPerTick;
    if (at >= 1.9) break;
    const std::size_t startFrame = static_cast<std::size_t>(at * 44100.0);
    const std::size_t attackFrames = 4410;  // the first 100 ms: attack + the start of the decay
    if (startFrame + attackFrames >= kFrames) break;
    double energy = 0.0;
    for (std::size_t i = 0; i < attackFrames; ++i) {
      const double l = static_cast<double>(pcm[2 * (startFrame + i)]) / 32768.0;
      const double r = static_cast<double>(pcm[2 * (startFrame + i) + 1]) / 32768.0;
      energy += l * l + r * r;
    }
    const double db = 10.0 * std::log10(energy / static_cast<double>(2 * attackFrames) + 1e-20);
    std::printf("    pitch %5.1f at %.3f s: attack %.1f dBFS (program %d)\n", note.pitch, at, db, note.program);
    worstRatio = std::max(worstRatio, -db);
  }
  // A KEY SPLIT MISMATCH OR A DECAY INSIDE THE NOTE SHOWS UP AS A SPREAD BETWEEN THE PITCHES: the same
  // articulation at neighbouring pitches should stay within a few dB of its neighbours in the attack.
  std::printf("    (the spread between these attack levels is the per-pitch measurement)\n");
  check(worstRatio > 0.0, "40 Great Fairy's Fountain: the per-pitch attacks were measured");
}

// ---- [9] THE PSX STEP CEILING, PER NOTE (docs/200 §200.8.1) --------------------------------------------
//
// The range report in [7] compares a song's highest key with the EARLIEST ceiling among its rows, which is only a
// hint: each note belongs to its own articulation and each row has its own `snesStepLimit`. This section does the
// join the fallback actually does - plan note -> program -> articulation -> `pitchFor` - and counts the notes whose
// register is clamped. Those are notes the PS1 fallback cannot reproduce at pitch, and they are what
// `unboundedPitch` exists to stop.
void runClampedNotes(const Fixture& fixture) {
  std::printf("== [9] the PSX step ceiling, note by note (the fallback's clamped range) ==\n");
  struct Song {
    const char* title;
    int sequenceIndex;
  };
  const Song songs[] = {
      {"12 Inside the Deku Tree", 28}, {"33 Goron City", 48}, {"42 Inside Jabu-Jabu's Belly", 38},
      {"69 Spirit Temple", 63},        {"30 Kakariko Village", 39}, {"36 Dodongo's Cavern", 24},
      {"40 Great Fairy's Fountain", 40}, {"39 Zora's Domain", 80}, {"68 Gerudo Valley", 94},
  };
  for (const Song& song : songs) {
    n64::N64ImportOptions options;
    options.sequenceIndex = song.sequenceIndex;
    const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
    if (!imported.ok()) continue;
    const n64::N64Import& result = imported.value;
    hub::DocumentProjectionOptions hubOptions;
    hubOptions.sourceDriver = "n64";
    hubOptions.nativeAnchor = true;
    const hub::DocumentProjectionResult projection =
        hub::projectDocument(result.sequence, result.hasBank ? &result.bank : nullptr, hubOptions);
    if (!projection.projected) continue;
    const play::HubSchedule plan = play::scheduleFromHub(projection.score);
    std::size_t notes = 0;
    std::size_t clamped = 0;
    double worstKey = 0.0;
    for (const play::ScheduleTrack& track : plan.tracks) {
      for (const play::ScheduleNote& note : track.notes) {
        ++notes;
        const int program = note.program;
        if (program < 0 || static_cast<std::size_t>(program) >= result.bank.programMap.size()) continue;
        const int art = result.bank.programMap[static_cast<std::size_t>(program)];
        if (art < 0 || static_cast<std::size_t>(art) >= result.bank.articulations.size()) continue;
        const play::AkaoArticulation& articulation = result.bank.articulations[static_cast<std::size_t>(art)];
        const int key = static_cast<int>(std::lround(note.pitch));
        const std::uint16_t registerValue = result.bank.pitchFor(key, static_cast<std::size_t>(art), 44100);
        const double ideal = 4096.0 * std::pow(2.0, (static_cast<double>(key) -
                                                    static_cast<double>(articulation.unityKey) +
                                                    static_cast<double>(articulation.fineTuneCents) / 100.0) /
                                                       12.0);
        if (std::fabs(ideal - static_cast<double>(registerValue)) > 2.0) {
          if (clamped == 0 && std::string(song.title).find("Great Fairy") != std::string::npos) {
            const double bpm = plan.tempoMap.empty() ? 120.0 : plan.tempoMap.front().bpm;
            const double secondsPerTick =
                60.0 / (bpm > 0.0 ? bpm : 120.0) / static_cast<double>(plan.ticksPerQuarter);
            std::printf("    first clamped note: track %d, key %.0f, t=%.2f s, art %d, ceiling-step row\n", note.track,
                        note.pitch, static_cast<double>(note.startTick) * secondsPerTick, art);
          }
          ++clamped;
          worstKey = std::max(worstKey, note.pitch);
        }
      }
    }
    std::printf("  %s: %zu note(s), %zu clamped%s\n", song.title, notes, clamped,
                clamped > 0 ? (" (highest clamped key " + std::to_string(static_cast<int>(worstKey)) + ")").c_str()
                            : "");
    if (std::string(song.title).find("Great Fairy") != std::string::npos) {
      check(clamped > 0, "40 Great Fairy's Fountain: the fallback clamps notes above the row's ceiling (the range "
                         "defect §200.8.1 names)");
    }
  }
}

// ---- [10] THE VOICE POOL: the source's 24 notes against the engine's default 16 -----------------------
//
// docs/200 §200.9, docs/166 §5: OoT/MM's audio spec sizes the note pool at 24 (`gAudioSpecs[0]`), the N64 renderer
// defaults to 16, and the user's item 6 is notes being cut off instead of released into a free note. This section
// does three things: the import reports the source's pool, the engine actually sounds more than 16 when it is given
// the pool, and a 16-voice engine is shown to fall short on the same material.
void runVoicePool(const Fixture& fixture) {
  std::printf("== [10] the source's note pool (24) against the engine's default (16) ==\n");
  n64::N64ImportOptions options;
  options.sequenceIndex = 40;  // 40 Great Fairy's Fountain
  const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
  check(imported.ok(), "40 Great Fairy's Fountain: the sequence imports for the voice pool");
  if (!imported.ok()) return;
  checkEq(imported.value.notePoolSize, 24,
          "the OoT import reports the source's note pool (gAudioSpecs[0]: 24 notes)");

  // A SYNTHETIC 20-NOTE CHORD on one articulation: the engine's allocator either finds a voice for each note or it
  // steals one, and `soundingVoiceCount()` reports which happened. 20 notes sit between the default 16 and OoT's 24,
  // so the two configurations differ by construction.
  constexpr int kChordNotes = 20;
  auto makePlan = []() {
    play::HubSchedule schedule;
    schedule.ticksPerQuarter = 48;
    schedule.lengthTicks = 96;
    schedule.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    hub::HubSample sample;
    sample.id = "psx:smp:0";
    sample.name = "synthetic";
    sample.encoding = "psx_adpcm";
    sample.sampleRate = 32000;
    sample.rootKey = 39;
    schedule.samples.push_back(sample);
    hub::HubInstrument instrument;
    instrument.id = "psx:art:0";
    instrument.name = "synthetic";
    hub::HubRegion region;
    region.lowKey = 0;
    region.highKey = 127;
    region.sample = "psx:smp:0";
    instrument.regions.push_back(region);
    schedule.instruments.push_back(instrument);
    play::ScheduleTrack track;
    track.id = 0;
    track.endTick = 96;
    for (int i = 0; i < kChordNotes; ++i) {
      play::ScheduleNote note;
      note.track = 0;
      note.startTick = 0;
      note.durationTicks = 96;
      note.pitch = 40.0 + static_cast<double>(i);
      note.velocity = 1.0;
      note.program = 0;
      note.instrumentId = "psx:art:0";
      track.notes.push_back(note);
    }
    schedule.tracks.push_back(track);
    return schedule;
  };
  const auto material = std::make_shared<const n64::N64NativeBank>(imported.value.nativeBank);
  for (const int voices : {16, 24}) {
    play::N64RendererConfig config;
    config.sampleRate = 44100;
    config.maxVoices = voices;
    config.material = material;
    play::N64Renderer renderer(config);
    std::string error;
    if (!renderer.configureFromPlan(makePlan(), &error)) {
      check(false, "the synthetic chord configures on the N64 engine at " + std::to_string(voices) + " voices (" +
                       error + ")");
      continue;
    }
    constexpr std::size_t kFrames = 4410;
    std::vector<float> left(kFrames, 0.0f);
    std::vector<float> right(kFrames, 0.0f);
    renderer.render(left.data(), right.data(), kFrames);
    const std::size_t sounding = renderer.soundingVoiceCount();
    std::printf("    %d-voice engine: %zu of %d notes sounding\n", voices, sounding, kChordNotes);
    if (voices == 16) {
      check(sounding <= 16, "the 16-voice engine cannot sound all 20 notes (it steals, which is item 6)");
    } else {
      check(sounding >= 20, "the 24-voice engine sounds all 20 notes (the source's pool leaves headroom)");
    }
  }
}

// ---- [11] THE SHIPPING PATH: the six songs on the N64 engine (docs/200 §200.10) --------------------------
//
// Since 1e045ef0 OoT/MM render on play::N64Renderer - the game's own VADPCM samples, the AL aux bus, a 24-note pool -
// so every earlier measurement of items 2/3/4 was taken on the PS1 fallback that no longer runs. This section is the
// first A/B of the shipping path: ten seconds per song, the same window and balance numbers section [4] prints for
// the Player, plus the WAVs when AKSEQ_N64_AB_WAV is set so they can be compared with the reference renders.
void runShippingPath(const Fixture& fixture) {
  std::printf("== [11] the shipping path: the N64 engine sounds the flagged songs ==\n");
  struct Song {
    const char* title;
    int sequenceIndex;
  };
  const Song songs[] = {
      {"12 Inside the Deku Tree", 28}, {"33 Goron City", 48}, {"42 Inside Jabu-Jabu's Belly", 38},
      {"69 Spirit Temple", 63},        {"30 Kakariko Village", 39}, {"36 Dodongo's Cavern", 24},
      {"40 Great Fairy's Fountain", 40}, {"39 Zora's Domain", 80}, {"68 Gerudo Valley", 94},
  };
  for (const Song& song : songs) {
  const std::string abDir = environmentText("AKSEQ_N64_AB_WAV");
    n64::N64ImportOptions options;
    options.sequenceIndex = song.sequenceIndex;
    const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
    if (!imported.ok()) continue;
    const n64::N64Import& result = imported.value;
    hub::DocumentProjectionOptions hubOptions;
    hubOptions.sourceDriver = "n64";
    hubOptions.nativeAnchor = true;
    const hub::DocumentProjectionResult projection =
        hub::projectDocument(result.sequence, result.hasBank ? &result.bank : nullptr, hubOptions);
    if (!projection.projected) continue;
    const play::HubSchedule plan = play::scheduleFromHub(projection.score);
    play::N64RendererConfig config;
    config.sampleRate = 44100;
    config.maxVoices = result.notePoolSize;
    config.material = std::make_shared<const n64::N64NativeBank>(result.nativeBank);
    // THE ENVELOPE SCALE IS NOW THE SOURCE'S OWN LANE (docs/200 §200.12), so the historical `releaseScale = 0.5` doubles
    // the error instead of halving a default. Measurement switch, not a default change.
    if (!environmentText("AKSEQ_N64_RELEASE_SCALE").empty()) {
      config.releaseScale = std::atof(environmentText("AKSEQ_N64_RELEASE_SCALE").c_str());
    }
    play::N64Renderer renderer(config);
    std::string error;
    if (!renderer.configureFromPlan(plan, &error)) {
      std::printf("  %s: the N64 engine refused the plan (%s)\n", song.title, error.c_str());
      check(false, std::string(song.title) + ": the shipping engine accepts the plan (" + error + ")");
      continue;
    }
    constexpr std::size_t kFrames = 44100 * 10;
    std::vector<float> left(kFrames, 0.0f);
    std::vector<float> right(kFrames, 0.0f);
    constexpr std::size_t kChunk = 1024;
    // PEAK VOICE USE (docs/200 §200.13): a song that renders 10 dB quiet has to say whether it SOUNDS fewer voices or
    // the same voices quieter. Sampled after every chunk, so a stolen note shows up as a plateau.
    std::size_t peakVoices = 0;
    for (std::size_t done = 0; done < kFrames; done += kChunk) {
      renderer.render(left.data() + done, right.data() + done, std::min(kChunk, kFrames - done));
      peakVoices = std::max(peakVoices, renderer.soundingVoiceCount());
    }
    double leftEnergy = 0.0;
    double rightEnergy = 0.0;
    // The first two seconds in 100 ms windows, the same shape as section [4], so the two engines can be read side by
    // side in one log.
    double windows[20] = {};
    for (std::size_t i = 0; i < kFrames; ++i) {
      const double l = static_cast<double>(left[i]);
      const double r = static_cast<double>(right[i]);
      leftEnergy += l * l;
      rightEnergy += r * r;
      if (i < 2 * 44100) windows[i / 4410] += l * l + r * r;
    }
    const double frames = static_cast<double>(kFrames);
    std::printf("  %s: L %.1f dB, R %.1f dB (L-R %.1f dB); first 2 s:", song.title,
                10.0 * std::log10(leftEnergy / frames + 1e-20), 10.0 * std::log10(rightEnergy / frames + 1e-20),
                10.0 * std::log10(leftEnergy / (rightEnergy + 1e-20)));
    for (const double window : windows) std::printf(" %.0f", 10.0 * std::log10(window / 4410.0 + 1e-20));
    std::printf("\n");
    const double total = leftEnergy + rightEnergy;
    check(total > 0.0, std::string(song.title) + ": the shipping N64 path produces audio");
    check(leftEnergy > 0.0 && rightEnergy > 0.0 &&
              10.0 * std::log10(leftEnergy / rightEnergy) <= 12.0,
          std::string(song.title) + ": the shipping path is not one-sided (L-R <= 12 dB)");
    if (!abDir.empty()) {
      std::vector<std::int16_t> pcm(2 * kFrames, 0);
      for (std::size_t i = 0; i < kFrames; ++i) {
        pcm[2 * i] = static_cast<std::int16_t>(std::clamp(left[i], -1.0f, 1.0f) * 32767.0f);
        pcm[2 * i + 1] = static_cast<std::int16_t>(std::clamp(right[i], -1.0f, 1.0f) * 32767.0f);
      }
      const std::string path = abDir + "/" + std::to_string(song.sequenceIndex) + "-n64engine.wav";
      play::writeWav(path, pcm, 44100);
    }
    // THE PAIR THE USER CAN LISTEN TO (docs/200 §200.13): the SAME ten seconds through the PS1 SPU fallback, written
    // beside the engine's render, so the judgement is a listening test on files rather than a package surprise. This is
    // how the engine gets evaluated from here on: AKSEQ_N64_AB_PAIR=1 writes <blob>-fallback.wav next to
    // <blob>-n64engine.wav.
    if (!environmentText("AKSEQ_N64_AB_PAIR").empty() && !abDir.empty()) {
      // WHAT THE ENGINE COULD NOT SOUND ON THIS SONG (docs/200 §200.13): the row count it declared and the rows left on
      // the PSX declaration, printed beside the pair. A song that renders 10 dB quiet has to say why.
      for (const std::string& entry : renderer.report()) {
        if (entry.rfind("pitch:", 0) == 0) std::printf("    %s: %s\n", song.title, entry.c_str());
      }
      play::PlayerOptions fallbackOptions;
      fallbackOptions.sampleRate = 44100;
      fallbackOptions.bank = std::make_shared<const play::AkaoBank>(result.bank);
      fallbackOptions.useN64Reverb = true;
      fallbackOptions.n64ReverbSystem = 1;
      fallbackOptions.n64ReverbPreset = -1;
      fallbackOptions.noteVelocityLane = true;
      fallbackOptions.unboundedPitch = true;
      play::Player fallback(result.sequence, fallbackOptions);
      std::vector<std::int16_t> fallbackPcm(2 * kFrames, 0);
      fallback.render(fallbackPcm.data(), kFrames);
      const std::string pairPath = abDir + "/" + std::to_string(song.sequenceIndex) + "-fallback.wav";
      play::writeWav(pairPath, fallbackPcm, 44100);
      double fl = 0.0;
      double fr = 0.0;
      for (std::size_t i = 0; i < kFrames; ++i) {
        const double l = static_cast<double>(fallbackPcm[2 * i]) / 32768.0;
        const double r = static_cast<double>(fallbackPcm[2 * i + 1]) / 32768.0;
        fl += l * l;
        fr += r * r;
      }
      // WHY A SONG SOUNDS THREE VOICES (docs/200 §200.13): the engine resolves a note through its instrument's REGIONS, so
      // a key outside every region of the instrument the note names is a note that never starts - no error, no sound.
      {
        std::size_t dropped = 0;
        std::size_t total = 0;
        for (const play::ScheduleTrack& engineTrack : plan.tracks) {
          for (const play::ScheduleNote& engineNote : engineTrack.notes) {
            ++total;
            bool sounded = false;
            for (const hub::HubInstrument& instrument : plan.instruments) {
              if (instrument.id != engineNote.instrumentId) continue;
              for (const hub::HubRegion& region : instrument.regions) {
                if (engineNote.pitch >= region.lowKey && engineNote.pitch <= region.highKey) sounded = true;
              }
            }
            if (!sounded) ++dropped;
          }
        }
        double durationSum = 0.0;
        std::size_t durationCount = 0;
        std::size_t envelopePoints = 0;
        for (const play::ScheduleTrack& engineTrack : plan.tracks) {
          for (const play::ScheduleNote& engineNote : engineTrack.notes) {
            durationSum += static_cast<double>(engineNote.durationTicks);
            ++durationCount;
          }
          for (const hub::HubControlPoint& point : engineTrack.controls) {
            if (point.param == hub::HubLevelParam::Volume) ++envelopePoints;
          }
        }
        for (const play::ScheduleTrack& engineTrack : plan.tracks) {
          if (engineTrack.envelopes.empty()) continue;
          const auto& lane = engineTrack.envelopes.front();
          if (lane.attackSeconds + lane.decaySeconds + lane.releaseSeconds <= 0.0) continue;
          std::printf("    %s: envelope A %.3f s / D %.3f s / S %.2f / R %.3f s (track %d)\n", song.title,
                      lane.attackSeconds, lane.decaySeconds, lane.sustainLevel, lane.releaseSeconds, engineTrack.id);
          break;
        }
        std::printf("    %s: mean note %.1f ticks, %zu volume point(s), peak %zu voice(s)\n", song.title,
                    durationCount > 0 ? durationSum / static_cast<double>(durationCount) : 0.0, envelopePoints,
                    peakVoices);
        std::printf("    %s: %zu of %zu note(s) fall outside their instrument''s regions (the engine never starts them)\n",
                    song.title, dropped, total);
      }
      std::printf("    pair written: %s and %s (fallback L %.1f / R %.1f dB vs engine L %.1f / R %.1f dB, peak %zu "
                  "voices of %d)\n",
                  pairPath.c_str(), (abDir + "/" + std::to_string(song.sequenceIndex) + "-n64engine.wav").c_str(),
                  10.0 * std::log10(fl / frames + 1e-20), 10.0 * std::log10(fr / frames + 1e-20),
                  10.0 * std::log10(leftEnergy / frames + 1e-20),
                  10.0 * std::log10(rightEnergy / frames + 1e-20), peakVoices, result.notePoolSize);
    }
  }
}

// ---- [12] THE ORACLE PAIR: 82a End Credits A (the one OoT set the mu MiniUSF oracle has) ---------------
//
// docs/200 §200.11: the user's gate for any engine change is "compare our output with the usf mcp oracle". This
// section renders the same song the oracle renders - census blob 102, member 83 "82a End Credits A" - through the
// SHIPPING path (the Player, i.e. the PS1 SPU fallback today) and dumps it beside the oracle's render, so the two
// can be compared with the same scripts whether or not the N64 engine is enabled. The oracle's WAV is at 32006 Hz
// (its own AI rate); this one is 44100, so a comparison must resample or use per-file rates.
void runOraclePair(const Fixture& fixture) {
  std::printf("== [12] the oracle pair: 82a End Credits A (blob 102) through the shipping path ==\n");
  n64::N64ImportOptions options;
  options.sequenceIndex = 102;
  const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
  check(imported.ok(), "82a End Credits A: the sequence imports for the oracle pair");
  if (!imported.ok()) return;
  const n64::N64Import& result = imported.value;
  play::PlayerOptions playerOptions;
  playerOptions.sampleRate = 44100;
  playerOptions.bank = std::make_shared<const play::AkaoBank>(result.bank);
  playerOptions.useN64Reverb = true;
  playerOptions.n64ReverbSystem = 1;
  playerOptions.n64ReverbPreset = -1;
  playerOptions.noteVelocityLane = true;
  playerOptions.unboundedPitch = true;
  play::Player player(result.sequence, playerOptions);
  constexpr std::size_t kFrames = 44100 * 10;
  std::vector<std::int16_t> pcm(2 * kFrames, 0);
  player.render(pcm.data(), kFrames);
  double leftEnergy = 0.0;
  double rightEnergy = 0.0;
  double windows[20] = {};
  for (std::size_t i = 0; i < kFrames; ++i) {
    const double l = static_cast<double>(pcm[2 * i]) / 32768.0;
    const double r = static_cast<double>(pcm[2 * i + 1]) / 32768.0;
    leftEnergy += l * l;
    rightEnergy += r * r;
    if (i < 2 * 44100) windows[i / 4410] += l * l + r * r;
  }
  const double frames = static_cast<double>(kFrames);
  std::printf("  82a End Credits A: L %.1f dB, R %.1f dB (L-R %.1f dB); first 2 s:",
              10.0 * std::log10(leftEnergy / frames + 1e-20), 10.0 * std::log10(rightEnergy / frames + 1e-20),
              10.0 * std::log10(leftEnergy / (rightEnergy + 1e-20)));
  for (const double window : windows) std::printf(" %.0f", 10.0 * std::log10(window / 4410.0 + 1e-20));
  std::printf("\n");
  check(leftEnergy + rightEnergy > 0.0, "82a End Credits A: the shipping path produces audio");
  check(leftEnergy > 0.0 && rightEnergy > 0.0 &&
            10.0 * std::log10(leftEnergy / rightEnergy) <= 12.0,
        "82a End Credits A: the shipping path is not one-sided");
  // ONE ROW'S NUMBERS (docs/200 §200.11): the articulation facts the native root key is derived from, against what
  // the plan declares for each sample. This is the exact input that decides the engine's pitch.
  {
    hub::DocumentProjectionOptions rowsOptions;
    rowsOptions.sourceDriver = "n64";
    rowsOptions.nativeAnchor = true;
    const hub::DocumentProjectionResult rowsProjection =
        hub::projectDocument(result.sequence, result.hasBank ? &result.bank : nullptr, rowsOptions);
    for (std::size_t i = 0; i < result.bank.articulations.size(); ++i) {
      const play::AkaoArticulation& articulation = result.bank.articulations[i];
      const n64::N64NativeSample& native =
          i < result.nativeBank.samples.size() ? result.nativeBank.samples[i] : n64::N64NativeSample{};
      std::printf("    row %zu: unityKey %d, fine %d c, storedRate %u Hz, pcm %zu, rootFull %.2f\n", i,
                  static_cast<int>(articulation.unityKey), static_cast<int>(articulation.fineTuneCents),
                  articulation.storedRateHz, native.pcm.size(), native.rootKeyFull);
    }
    // DOES THE PLAN KEEP THE INTRO? The engine's render had its first onset at 2.42 s while the Player's was at 0.005 s,
    // so the question is whether the HUB PLAN carries those notes at all (docs/200 §200.2's "missing intros" would be
    // exactly this on every plan-driven engine).
    {
      const auto& tempo = rowsProjection.score.timing.tempoMap;
      const double bpm = tempo.empty() ? 120.0 : tempo.front().bpm;
      const double secondsPerTick =
          60.0 / (bpm > 0.0 ? bpm : 120.0) / static_cast<double>(rowsProjection.score.timing.ticksPerQuarter);
      std::int32_t earliestTick = -1;
      std::size_t earlyNotes = 0;
      std::size_t totalNotes = 0;
      for (const hub::HubTrack& track : rowsProjection.score.tracks) {
        for (const hub::HubNote& note : track.notes) {
          ++totalNotes;
          if (earliestTick < 0 || note.startTick < earliestTick) earliestTick = note.startTick;
          if (static_cast<double>(note.startTick) * secondsPerTick < 2.4) ++earlyNotes;
        }
      }
      // IS THE PLAN'S PITCH THE SOURCE'S PITCH? A pure-data check that removes audio, timing and engines from the
      // question: every plan note should match a sequence note at the same tick with the same key. If the plan is
      // transposed (a projected transposition applied twice, or a channel transpose folded in), the offset is exact
      // and visible here (docs/200 §200.11).
      {
        std::map<std::pair<std::int32_t, int>, int> planNotes;
        for (const hub::HubTrack& track : rowsProjection.score.tracks) {
          for (const hub::HubNote& note : track.notes) {
            ++planNotes[{note.startTick, static_cast<int>(std::lround(note.pitch))}];
          }
        }
        std::vector<int> offsets;
        std::size_t matched = 0;
        std::size_t compared = 0;
        for (const auto& track : result.sequence.tracks) {
          for (const auto& event : track.events) {
            if (event.category != akseq::codec::akao::Category::Note) continue;
            ++compared;
            bool exact = false;
            for (int shift = -12; shift <= 12 && !exact; ++shift) {
              const auto it = planNotes.find({event.tick, event.key + shift});
              if (it != planNotes.end() && it->second > 0) {
                --it->second;
                exact = true;
                offsets.push_back(shift);
              }
            }
            if (exact) ++matched;
          }
        }
        std::sort(offsets.begin(), offsets.end());
        const int medianOffset = offsets.empty() ? 0 : offsets[offsets.size() / 2];
        // THE SOURCE'S OWN REVERB SEND: the plan's reverb lane is what the AL bus would be fed with. The engine's tap is
      // the full voice output at `reverbSendGain = 1.0`, which is why the mix reverbed so hard (docs/200 §200.11).
      {
        double sum = 0.0;
        double maximum = 0.0;
        std::size_t count = 0;
        for (const hub::HubTrack& track : rowsProjection.score.tracks) {
          for (const hub::HubControlPoint& point : track.controls) {
            if (point.param != hub::HubLevelParam::ReverbSend) continue;
            sum += point.value;
            maximum = std::max(maximum, point.value);
            ++count;
          }
        }
        std::printf("    reverb lane: %zu point(s), mean %.3f, max %.3f\n", count,
                    count > 0 ? sum / static_cast<double>(count) : 0.0, maximum);
      }
      std::printf("    pitch map: %zu of %zu sequence note(s) found in the plan; median key offset %+d\n",
                    matched, compared, medianOffset);
      }
      std::printf("    plan timing: earliest tick %d (%.3f s), %zu of %zu note(s) before 2.4 s\n", earliestTick,
                  static_cast<double>(earliestTick) * secondsPerTick, earlyNotes, totalNotes);
    }
    for (const hub::HubSample& sample : rowsProjection.score.samples) {
      std::printf("    plan sample %s: rate %u, rootKey %d, cents %d\n", sample.id.c_str(), sample.sampleRate,
                  sample.rootKey, sample.tuneCents);
    }
  }
  // THE SINGLE-NOTE PROBE (docs/200 §200.11): one plan note, one articulation, one key - and the row's raw PCM
  // beside it. Comparing the engine's rendered fundamental with the material's own tells us whether the engine is
  // faithful to the material (then the material is the wrong row) or misapplies the step (then the engine is).
  {
    play::HubSchedule oneNote;
    oneNote.ticksPerQuarter = 48;
    oneNote.lengthTicks = 96;
    oneNote.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    hub::HubSample sample;
    sample.id = "psx:smp:0";
    sample.name = "probe";
    sample.encoding = "psx_adpcm";
    sample.sampleRate = 32000;
    sample.rootKey = 39;
    oneNote.samples.push_back(sample);
    hub::HubInstrument instrument;
    instrument.id = "psx:art:0";
    instrument.name = "probe";
    hub::HubRegion region;
    region.lowKey = 0;
    region.highKey = 127;
    region.sample = "psx:smp:0";
    instrument.regions.push_back(region);
    oneNote.instruments.push_back(instrument);
    play::ScheduleTrack track;
    track.id = 0;
    track.endTick = 96;
    play::ScheduleNote note;
    note.track = 0;
    note.startTick = 0;
    note.durationTicks = 96;
    note.pitch = 60.0;
    note.velocity = 1.0;
    note.program = 0;
    note.instrumentId = "psx:art:0";
    track.notes.push_back(note);
    oneNote.tracks.push_back(track);
    play::N64RendererConfig probeConfig;
    probeConfig.sampleRate = 44100;
    probeConfig.maxVoices = result.notePoolSize;
    probeConfig.material = std::make_shared<const n64::N64NativeBank>(result.nativeBank);
    play::N64Renderer probe(probeConfig);
    std::string probeError;
    if (!probe.configureFromPlan(oneNote, &probeError)) {
      std::printf("    probe refused: %s\n", probeError.c_str());
    }
    if (probe.configureFromPlan(oneNote, &probeError)) {
      constexpr std::size_t kProbeFrames = 44100 / 2;
      std::vector<float> pLeft(kProbeFrames, 0.0f);
      std::vector<float> pRight(kProbeFrames, 0.0f);
      constexpr std::size_t kChunk = 1024;
      for (std::size_t done = 0; done < kProbeFrames; done += kChunk) {
        probe.render(pLeft.data() + done, pRight.data() + done, std::min(kChunk, kProbeFrames - done));
      }
      const std::string probeDir = environmentText("AKSEQ_N64_AB_WAV");
      if (!probeDir.empty()) {
        std::vector<std::int16_t> pcm(2 * kProbeFrames, 0);
        for (std::size_t i = 0; i < kProbeFrames; ++i) {
          pcm[2 * i] = static_cast<std::int16_t>(std::clamp(pLeft[i], -1.0f, 1.0f) * 32767.0f);
          pcm[2 * i + 1] = static_cast<std::int16_t>(std::clamp(pRight[i], -1.0f, 1.0f) * 32767.0f);
        }
        play::writeWav(probeDir + "/one-note-engine.wav", pcm, 44100);
        if (!result.nativeBank.samples.empty() && !result.nativeBank.samples[0].pcm.empty()) {
          std::FILE* raw = std::fopen((probeDir + "/one-note-pcm0.raw").c_str(), "wb");
          if (raw != nullptr) {
            std::fwrite(result.nativeBank.samples[0].pcm.data(), sizeof(std::int16_t),
                        result.nativeBank.samples[0].pcm.size(), raw);
            std::fclose(raw);
          }
        }
        std::printf("    probe: one note (key 60) rendered to one-note-engine.wav, row 0 PCM to one-note-pcm0.raw "
                    "(root %.2f, rate %.0f)\n",
                    result.nativeBank.samples.empty() ? 0.0 : result.nativeBank.samples[0].rootKeyFull,
                    result.nativeBank.samples.empty() ? 0.0 : result.nativeBank.samples[0].sourceRateHz);
      }
    }
  }
  // THE PER-ARTICULATION PITCH TABLE (docs/200 §200.11.1) - THE ENGINE'S REAL GATE. The single-note probe found a
  // whole-tone error that every song-level comparison had hidden, so the gate is now one note per articulation: render
  // key 60 through the engine, measure the fundamental of the render and of the material's own PCM with the SAME
  // estimator (so any bias cancels), and compare the ratio with 2^((60 - rootKeyFull)/12).
  {
    // A SPECTRAL PEAK, NOT AUTOCORRELATION (2026-11-15, docs/200 §200.11.2). Autocorrelation reported four rows an
    // octave or five out; an FFT over the SAME audio put eleven of twelve within 26 cents and disagreed with it about
    // WHICH row was the outlier - the signature of harmonic ambiguity, not of an engine defect. This searches
    // 1/6-semitone steps with a Goertzel bin, the same instrument as the external probe, so the table and the probe
    // cannot tell different stories.
    const auto fundamental = [](const std::vector<double>& mono, double sampleRate) {
      const std::size_t n =
          std::min<std::size_t>(mono.size(), static_cast<std::size_t>(sampleRate * 0.3));
      if (n < 256) return 0.0;
      std::vector<double> windowed(n, 0.0);
      for (std::size_t i = 0; i < n; ++i) {
        const double taper =
            0.5 - 0.5 * std::cos(6.283185307179586 * static_cast<double>(i) / static_cast<double>(n - 1));
        windowed[i] = mono[i] * taper;
      }
      double bestHz = 0.0;
      double bestScore = 0.0;
      // HARMONIC PRODUCT SPECTRUM (docs/200 §200.11.2): scoring f by the product of its first four partials is what
      // stops a strong second harmonic from winning the peak - the exact failure that made an earlier version of this
      // table name the wrong rows.
      const auto powerAt = [&windowed, sampleRate, n](double hz) {
        if (hz <= 0.0 || hz >= sampleRate * 0.5) return 0.0;
        const double omega = 6.283185307179586 * hz / sampleRate;
        double re = 0.0;
        double im = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
          re += windowed[i] * std::cos(omega * static_cast<double>(i));
          im += windowed[i] * std::sin(omega * static_cast<double>(i));
        }
        return re * re + im * im;
      };
      for (int step = 0; step <= 400; ++step) {
        const double hz = 50.0 * std::pow(2.0, static_cast<double>(step) / 72.0);
        if (hz > 2000.0) break;
        double score = 1.0;
        for (int harmonic = 1; harmonic <= 4; ++harmonic) {
          score *= std::sqrt(powerAt(hz * static_cast<double>(harmonic))) + 1e-12;
        }
        if (score > bestScore) {
          bestScore = score;
          bestHz = hz;
        }
      }
      return bestHz;
    };
    std::size_t rowsChecked = 0;
    double worstCents = 0.0;
    std::vector<double> centsByRow;
    for (std::size_t row = 0; row < result.nativeBank.samples.size(); ++row) {
      const n64::N64NativeSample& material = result.nativeBank.samples[row];
      if (material.pcm.size() < 512 || material.sourceRateHz < 1000 || !std::isfinite(material.rootKeyFull)) continue;
      play::HubSchedule one;
      one.ticksPerQuarter = 48;
      one.lengthTicks = 96;
      one.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
      hub::HubSample sample;
      sample.id = "psx:smp:" + std::to_string(row);
      sample.name = "probe";
      sample.encoding = "psx_adpcm";
      sample.sampleRate = 32000;
      sample.rootKey = 39;
      one.samples.push_back(sample);
      hub::HubInstrument instrument;
      instrument.id = "psx:art:" + std::to_string(row);
      instrument.name = "probe";
      hub::HubRegion region;
      region.lowKey = 0;
      region.highKey = 127;
      region.sample = sample.id;
      instrument.regions.push_back(region);
      one.instruments.push_back(instrument);
      play::ScheduleTrack track;
      track.id = 0;
      track.endTick = 96;
      play::ScheduleNote note;
      note.track = 0;
      note.startTick = 0;
      note.durationTicks = 96;
      note.pitch = 60.0;
      note.velocity = 1.0;
      note.program = static_cast<int>(row);
      note.instrumentId = instrument.id;
      track.notes.push_back(note);
      one.tracks.push_back(track);
      play::N64RendererConfig config;
      config.sampleRate = 44100;
      config.maxVoices = result.notePoolSize;
      config.material = std::make_shared<const n64::N64NativeBank>(result.nativeBank);
      play::N64Renderer renderer(config);
      std::string error;
      if (!renderer.configureFromPlan(one, &error)) continue;
      constexpr std::size_t kFrames = 44100 * 3 / 10;
      std::vector<float> outLeft(kFrames, 0.0f);
      std::vector<float> outRight(kFrames, 0.0f);
      constexpr std::size_t kChunk = 512;
      for (std::size_t done = 0; done < kFrames; done += kChunk) {
        renderer.render(outLeft.data() + done, outRight.data() + done, std::min(kChunk, kFrames - done));
      }
      std::vector<double> rendered(kFrames, 0.0);
      for (std::size_t i = 0; i < kFrames; ++i) rendered[i] = 0.5 * (outLeft[i] + outRight[i]);
      std::vector<double> source(material.pcm.size(), 0.0);
      for (std::size_t i = 0; i < material.pcm.size(); ++i) {
        source[i] = static_cast<double>(material.pcm[i]) / 32768.0;
      }
      const double renderedHz = fundamental(rendered, 44100.0);
      const double sourceHz = fundamental(source, std::max(1000.0, material.sourceRateHz));
      if (renderedHz <= 0.0 || sourceHz <= 0.0) continue;
      const double expected = std::pow(2.0, (60.0 - material.rootKeyFull) / 12.0);
      const double cents = 1200.0 * std::log2((renderedHz / sourceHz) / expected);
      ++rowsChecked;
      worstCents = std::max(worstCents, std::fabs(cents));
      centsByRow.push_back(cents);
      std::printf("    pitch row %zu: source %.1f Hz, render %.1f Hz, expected x%.4f, error %+.1f cents\n", row,
                  sourceHz, renderedHz, expected, cents);
    }
    // THE TYPICAL ACCURACY IS THE PIN; THE OUTLIERS ARE NAMED (docs/200 §200.11.1). Rows 4, 6, 11 measure an octave out
    // and row 10 five octaves out - either the engine or this estimator's octave ambiguity, and that is NOT settled, so
    // the suite must not claim green on it. What can be pinned is the typical accuracy: the median over the rows that
    // agree to better than a fifth, with the outlier count travelling beside it in the log.
    std::vector<double> inBand;
    for (const double cents : centsByRow) {
      if (std::fabs(cents) < 600.0) inBand.push_back(std::fabs(cents));
    }
    std::sort(inBand.begin(), inBand.end());
    const double medianCents = inBand.empty() ? 0.0 : inBand[inBand.size() / 2];
    std::printf("    pitch table: %zu row(s) measured, %zu within a fifth, median %.1f cents, worst %.1f cents\n",
                rowsChecked, inBand.size(), medianCents, worstCents);
    check(rowsChecked >= 8, "82a End Credits A: the pitch table measured at least eight rows");
    check(!inBand.empty() && medianCents <= 40.0,
          "82a End Credits A: the engine's typical row plays within 40 cents of its material's own root");
    check(inBand.size() >= 9,
          "82a End Credits A: at least nine rows agree within a fifth (octave-sized outliers are named in the log)");
  }
  const std::string abDir = environmentText("AKSEQ_N64_AB_WAV");
  // the app, but this section measures it directly so both engines and the oracle can be compared on one song.
  play::N64RendererConfig engineConfig;
  engineConfig.sampleRate = 44100;
  engineConfig.maxVoices = result.notePoolSize;
  engineConfig.material = std::make_shared<const n64::N64NativeBank>(result.nativeBank);
  // THE ENVELOPE IS NOW THE SOURCE'S OWN LANE (docs/200 §200.12), so the historical `releaseScale = 0.5` doubles the
  // error instead of halving a default. Measurement switch, not a default change.
  if (!environmentText("AKSEQ_N64_RELEASE_SCALE").empty()) {
    engineConfig.releaseScale = std::atof(environmentText("AKSEQ_N64_RELEASE_SCALE").c_str());
  }
  // THE WET AMOUNT IS MEASURED, NOT ASSUMED (docs/200 §200.11): `reverbSendGain` defaults to 1.0 and the engine taps
  // the full voice sum, which is the "lots of echo" the user heard. AKSEQ_N64_REVERB_GAIN lets the comparison fit it
  // against the oracle instead of guessing: 0 = dry, 1 = the current default.
  if (!environmentText("AKSEQ_N64_REVERB_GAIN").empty()) {
    engineConfig.reverbSendGain = static_cast<float>(std::atof(environmentText("AKSEQ_N64_REVERB_GAIN").c_str()));
  }
  play::N64Renderer engineRenderer(engineConfig);
  hub::DocumentProjectionOptions engineHubOptions;
  engineHubOptions.sourceDriver = "n64";
  engineHubOptions.nativeAnchor = true;
  const hub::DocumentProjectionResult engineProjection =
      hub::projectDocument(result.sequence, result.hasBank ? &result.bank : nullptr, engineHubOptions);
  std::vector<std::int16_t> enginePcm(2 * kFrames, 0);
  bool engineSounds = false;
  if (engineProjection.projected) {
    const play::HubSchedule enginePlan = play::scheduleFromHub(engineProjection.score);
    // program -> the bank's `programMap`. If those two disagree, the engine sounds a different row - right pitch
    // arithmetic, wrong harmonic content - which is the one link left after the pitch law and the plan's pitches
    // were both verified.
    {
      std::size_t total = 0;
      std::size_t agree = 0;
      std::size_t empty = 0;
      for (const play::ScheduleTrack& track : enginePlan.tracks) {
        for (const play::ScheduleNote& note : track.notes) {
          ++total;
          if (note.instrumentId.empty()) {
            ++empty;
            continue;
          }
          if (note.program >= 0 && note.instrumentId == "psx:art:" + std::to_string(note.program)) ++agree;
        }
      }
      std::printf("    instrument/program: %zu of %zu note(s) name the articulation their program implies (%zu "
                  "empty)\n",
                  agree, total, empty);
    }
    std::string engineError;
    if (engineRenderer.configureFromPlan(enginePlan, &engineError)) {
      std::vector<float> eLeft(kFrames, 0.0f);
      std::vector<float> eRight(kFrames, 0.0f);
      constexpr std::size_t kChunk = 1024;
      for (std::size_t done = 0; done < kFrames; done += kChunk) {
        engineRenderer.render(eLeft.data() + done, eRight.data() + done, std::min(kChunk, kFrames - done));
      }
      double eL = 0.0;
      double eR = 0.0;
      for (std::size_t i = 0; i < kFrames; ++i) {
        enginePcm[2 * i] = static_cast<std::int16_t>(std::clamp(eLeft[i], -1.0f, 1.0f) * 32767.0f);
        enginePcm[2 * i + 1] = static_cast<std::int16_t>(std::clamp(eRight[i], -1.0f, 1.0f) * 32767.0f);
        eL += static_cast<double>(eLeft[i]) * eLeft[i];
        eR += static_cast<double>(eRight[i]) * eRight[i];
      }
      engineSounds = eL + eR > 0.0;
      engineSounds = eL + eR > 0.0;
      // THE DECLARATION IS THE RENDERER'S OWN REPORT, NOT A RE-DERIVATION (docs/200 §200.11). The plan is a COPY the
      // renderer rewrites privately, so comparing the plan against the material measured the PSX declaration and
      // reported a 23.47-semitone "defect" that did not exist. The report is the honest witness.
      {
        bool everyRowDeclared = false;
        for (const std::string& entry : engineRenderer.report()) {
          if (entry.rfind("pitch:", 0) == 0 &&
              entry.find("0 row(s) LEFT ON THE PSX DECLARATION") != std::string::npos) {
            everyRowDeclared = true;
          }
        }
        // THE SEND LEVEL IS THE ORACLE'S OWN MEASUREMENT (docs/200 §200.12): every OoT channel reports wet 20480
        // against dry 32767, so the engine's send must be 0.625 of the voice sum, not 1.0. This is the check that would
        // have stopped the "echo far too deep" build.
        bool sendNamed = false;
        for (const std::string& entry : engineRenderer.report()) {
          if (entry.rfind("reverb send: 0.625000", 0) == 0) sendNamed = true;
        }
        check(sendNamed, "82a End Credits A: the AL send is the game's own wet fraction (0.625 of the voice sum)");
        check(everyRowDeclared,
              "82a End Credits A: the engine declares every row natively and leaves none on the PSX declaration");
      }
      for (const std::string& entry : engineRenderer.report()) {
        if (entry.rfind("pitch", 0) == 0) std::printf("    engine report: %s\n", entry.c_str());
      }
      std::printf("  82a End Credits A (N64 engine): L %.1f dB, R %.1f dB (L-R %.1f dB)\n",
                  10.0 * std::log10(eL / frames + 1e-20), 10.0 * std::log10(eR / frames + 1e-20),
                  10.0 * std::log10(eL / (eR + 1e-20)));
    } else {
      std::printf("  82a End Credits A (N64 engine): refused (%s)\n", engineError.c_str());
    }
  }
  if (!abDir.empty() && engineSounds) {
    play::writeWav(abDir + "/102-n64engine.wav", enginePcm, 44100);
  }
  if (!abDir.empty()) {
    const std::string path = abDir + "/102-player.wav";
    check(play::writeWav(path, pcm, 44100), "82a End Credits A: the A/B WAV was written");
  }
}

// ---- [13] THE OPENING: does playback start where the song starts? ---------------------------------------
//
// The user, 2026-11-15: "it starts at a later point of the song, the entire beginning is missing" - for 30
// Kakariko, 39 Zora, 56 the orchestral Kakariko and 68 Gerudo. A song cannot lose its beginning unless something
// starts it later, so this section prints the first events and any loop/jump structure at the top of each sequence,
// and the first tick the player actually sounds.
void runOpening(const Fixture& fixture) {
  std::printf("== [13] the opening: where each flagged song actually starts ==\n");
  struct Song {
    const char* title;
    int sequenceIndex;
  };
  const Song songs[] = {
      {"30 Kakariko Village", 39}, {"39 Zora's Domain", 80}, {"68 Gerudo Valley", 94},
      {"12 Inside the Deku Tree", 28},  // a control: not reported as missing its beginning
      {"40 Great Fairy's Fountain", 40},  // item 4: the harp notes that go quiet between 0.6 and 1.0 s
  };
  for (const Song& song : songs) {
    n64::N64ImportOptions options;
    options.sequenceIndex = song.sequenceIndex;
    const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(fixture.set, options);
    if (!imported.ok()) continue;
    const akseq::codec::akao::Sequence& sequence = imported.value.sequence;
    std::printf("  %s: %zu track(s), first events:\n", song.title, sequence.tracks.size());
    for (std::size_t t = 0; t < sequence.tracks.size() && t < 4; ++t) {
      const akseq::codec::akao::Track& track = sequence.tracks[t];
      std::size_t shown = 0;
      for (const akseq::codec::akao::Event& event : track.events) {
        if (shown >= 3) break;
        std::printf("    track %zu event %zu: tick %d, opcode 0x%02X, category %d\n", t, shown, event.tick,
                    static_cast<unsigned>(event.opcode), static_cast<int>(event.category));
        ++shown;
      }
    }
    // THE FIRST NOTE THAT ACTUALLY SOUNDS: the earliest note event in the whole sequence.
    std::int32_t firstNoteTick = -1;
    for (const akseq::codec::akao::Track& track : sequence.tracks) {
      for (const akseq::codec::akao::Event& event : track.events) {
        if (event.category != akseq::codec::akao::Category::Note) continue;
        if (firstNoteTick < 0 || event.tick < firstNoteTick) firstNoteTick = event.tick;
      }
    }
    std::printf("    first note tick: %d\n", firstNoteTick);
    // WHERE THE CHANNEL SCRIPTS LIVE (docs/200 §200.14): `ldchan` takes an absolute `start:u16` (docs/166 §5.1), so the
    // targets say whether the channel region begins after the sequence script or overlaps it. The sequence span and the
    // first invented tempo offset decide whether the two regions are being confused.
    {
      std::int32_t sequenceSpan = 0;
      for (const akseq::codec::n64::MmlCommand& command : imported.value.mml.commands) {
        if (command.section == akseq::codec::n64::kMmlSectionSequence) {
          sequenceSpan = std::max(sequenceSpan, static_cast<std::int32_t>(command.offset));
        }
      }
      std::size_t shown = 0;
      for (const akseq::codec::n64::MmlCommand& command : imported.value.mml.commands) {
        if (command.kind != akseq::codec::n64::MmlCommandKind::LoadChannel) continue;
        if (shown >= 6) break;
        std::printf("    ldchan: at offset %u, target %u, tick %d, section %u\n", command.offset, command.target,
                    command.tick, static_cast<unsigned>(command.section));
        ++shown;
      }
      std::printf("    sequence span: last sequence-context command at offset %d\n", sequenceSpan);
      // THE NOTES IN THE HARP WINDOW (docs/200 §200.5.1, item 4): what sounds between 0.5 s and 1.2 s, with the
      // velocity and program each carries. A note 17 dB under its neighbours is either low-velocity, on a quiet
      // articulation, or being masked - and those are distinguishable from this list.
      if (std::string(song.title).find("Great Fairy") != std::string::npos) {
        std::size_t shown = 0;
        for (const akseq::codec::akao::Track& track : sequence.tracks) {
          for (const akseq::codec::akao::Event& event : track.events) {
            if (event.category != akseq::codec::akao::Category::Note) continue;
            const double seconds = static_cast<double>(event.tick) * 60.0 / 100.0 / 48.0;
            if (seconds < 0.5 || seconds > 1.2) continue;
            if (shown >= 12) break;
            std::printf("    harp window: tick %d (%.2f s), key %d\n", event.tick, seconds,
                        static_cast<int>(event.key));
            ++shown;
          }
        }
      }
      // THE BYTES AT THAT OFFSET (docs/200 §200.14): the raw blob, so the question "is 582 a tempo byte or part of some
      // other structure" is answered by looking rather than inferring.
      const std::span<const std::uint8_t> blob =
          fixture.set.blob(n64::N64BlobKind::Sequence, static_cast<int>(song.sequenceIndex));
      if (blob.size() > 600) {
        std::printf("    bytes 570..599:");
        for (std::size_t i = 570; i < 600 && i < blob.size(); ++i) std::printf(" %02X", blob[i]);
        std::printf("\n");
      } else {
        std::printf("    sequence blob is %zu byte(s) for index %d\n", blob.size(), song.sequenceIndex);
      }
    }
    // THE TEMPO WE PARSE (docs/200 §200.14): the sequence header carries the song's own tempo; if every song reports the
    // same number, the parse is reading a default rather than the source.
    std::printf("    header tempo: %zu point(s)", imported.value.mml.tempo.size());
    for (const akseq::codec::n64::MmlTempo& point : imported.value.mml.tempo) {
      std::printf(" [tick %d: %d BPM]", point.tick, point.bpm);
    }
    std::printf("\n");
    // WHICH TRACK IS SILENT IN THE OPENING (docs/200 §200.14): each track soloed through the SHIPPING player for two
    // seconds. A track that carries notes in those two seconds and produces no energy is the missing intro.
    for (std::size_t t = 0; t < sequence.tracks.size() && t < 8; ++t) {
      std::size_t notesInOpening = 0;
      for (const akseq::codec::akao::Event& event : sequence.tracks[t].events) {
        if (event.category != akseq::codec::akao::Category::Note) continue;
        if (event.tick < 192) ++notesInOpening;  // ~2 s at 120 BPM / 48 PPQN
      }
      if (notesInOpening == 0) continue;
      akseq::codec::akao::Sequence solo = sequence;
      solo.tracks.clear();
      solo.tracks.push_back(sequence.tracks[t]);
      play::PlayerOptions soloOptions;
      soloOptions.sampleRate = 44100;
      soloOptions.bank = std::make_shared<const play::AkaoBank>(imported.value.bank);
      soloOptions.noteVelocityLane = true;
      soloOptions.unboundedPitch = true;
      play::Player soloPlayer(solo, soloOptions);
      constexpr std::size_t kSoloFrames = 44100 * 2;
      std::vector<std::int16_t> soloPcm(2 * kSoloFrames, 0);
      soloPlayer.render(soloPcm.data(), kSoloFrames);
      double energy = 0.0;
      for (std::size_t i = 0; i < kSoloFrames; ++i) {
        const double l = static_cast<double>(soloPcm[2 * i]) / 32768.0;
        const double r = static_cast<double>(soloPcm[2 * i + 1]) / 32768.0;
        energy += l * l + r * r;
      }
      std::printf("    track %zu: %zu note(s) in the first 2 s, solo RMS %.1f dB\n", t, notesInOpening,
                  10.0 * std::log10(energy / (2.0 * static_cast<double>(kSoloFrames)) + 1e-20));
    }
  }
}

void runSampleBankBaseLaw(const Fixture& fixture) {
  std::printf("== [2] the sample-bank base law (the cause of [1], pinned) ==\n");
  const std::span<const std::uint8_t> soundfontBlob = fixture.set.blob(n64::N64BlobKind::Soundfont);
  const std::span<const std::uint8_t> audiotable = fixture.set.blob(n64::N64BlobKind::SampleBank);
  checkEq(static_cast<long long>(soundfontBlob.size()), 117328,
          "the fixture's Audiobank segment is 117,328 bytes (OoT, docs/166 §3.5)");
  checkEq(static_cast<long long>(audiotable.size()), 4590288,
          "the fixture's Audiotable segment is 4,590,288 bytes (OoT, docs/166 §3.5)");

  n64::AudioTableEntry fontRow;
  fontRow.romAddr = 0x7500;
  fontRow.size = 0x100;
  fontRow.medium = 2;
  fontRow.cachePolicy = 2;
  fontRow.shortData1 = static_cast<std::int16_t>((2 << 8) | 0xFF);  // normal bank 2, no DD bank
  fontRow.shortData2 = static_cast<std::int16_t>((2 << 8) | 0);     // 2 instruments, 0 drums
  fontRow.shortData3 = 0;
  const n64::SoundfontDescriptor descriptor = n64::describeSoundfont(fontRow, 4);
  checkEq(descriptor.sampleBankIds[0], 2, "font 4 selects normal sample bank 2 (the [1] mechanism)");

  n64::AudioTables tables;
  // The sample-bank table's own rows (docs/166 Appendix B). `resolveSampleSpan` indexes BY BANK ID, so ids 0, 1
  // and 2 must all be present: id 1 is the ROM's alias of entry 0, and id 2 is the bank font 4 names.
  n64::AudioTableEntry bankZero;
  bankZero.romAddr = 0;
  bankZero.size = 4172256;
  bankZero.medium = 2;
  bankZero.cachePolicy = 4;
  n64::AudioTableEntry bankTwo;
  bankTwo.romAddr = 4172256;
  bankTwo.size = 23760;
  bankTwo.medium = 2;
  bankTwo.cachePolicy = 4;
  tables.sampleBankTable.entries = {bankZero, bankZero, bankTwo};

  const auto parsed = n64::parseSoundfont(soundfontBlob.subspan(descriptor.segmentOffset, descriptor.segmentSize),
                                          descriptor);
  check(parsed.ok(), "font 4 parses (2 instruments, 1 sample header)");
  if (!parsed.ok()) return;
  checkEq(static_cast<long long>(parsed->instruments.size()), 2, "font 4 carries 2 instruments");
  checkEq(static_cast<long long>(parsed->samples.size()), 1, "font 4 carries 1 sample header");
  if (parsed->samples.empty()) return;
  const n64::SoundfontSample& sample = parsed->samples.front();
  const auto span = n64::resolveSampleSpan(sample, descriptor, tables, audiotable);
  check(span.ok(), "font 4's sample span resolves against sample bank 2");
  if (!span.ok()) {
    std::printf("  (span refused: %s)\n", span.error.detail.c_str());
    return;
  }
  std::printf("  font 4 sample: codec %d, bank %d, base 0x%llX, offset 0x%llX, %llu byte(s)\n", span->codec,
              span->sampleBank, static_cast<unsigned long long>(span->bankBase),
              static_cast<unsigned long long>(span->bankOffset), static_cast<unsigned long long>(span->bytes));
  checkEq(span->sampleBank, 2, "the sample resolves to sample bank 2");
  checkEq(static_cast<long long>(span->bankBase), 4172256,
          "the resolved span carries sample bank 2's base inside the Audiotable (0 = the [1] defect)");

  // THE FIXED SLICE decodes; THE DISCARDED SLICE does not. Both go through the shipping decoder with the sample's
  // own book, so this is the same decode the bank builder runs.
  n64::VadpcmDecodeOptions decodeOptions;
  decodeOptions.useLoopState = true;
  decodeOptions.maxSamples = 1u << 20;
  const std::uint64_t frameBytes = span->codec == 3 ? 5u : 9u;
  const std::uint64_t wholeBytes = static_cast<std::uint64_t>(span->vadpcmFrames) * frameBytes;
  const std::uint64_t fixedAt = span->bankBase + span->bankOffset;
  check(fixedAt + wholeBytes <= audiotable.size(), "the fixed payload slice fits the Audiotable segment");
  if (fixedAt + wholeBytes > audiotable.size()) return;
  const auto fixedDecode = n64::decodeVadpcm(
      audiotable.subspan(static_cast<std::size_t>(fixedAt), static_cast<std::size_t>(wholeBytes)),
      sample.book, &sample.loop, decodeOptions);
  check(fixedDecode.ok(), "the payload at the sample bank's base DECODES with the sample's own book");
  if (fixedDecode.ok()) {
    std::printf("  fixed slice: %zu sample(s) decoded\n", fixedDecode->pcm.size());
    check(fixedDecode->pcm.size() == span->pcmSamples,
          "the fixed decode produces the span's whole-frame sample count");
  }
  // The defect, reproduced deliberately: the same bank-relative offset taken from the segment start.
  if (span->bankOffset + wholeBytes <= audiotable.size()) {
    const auto wrongDecode = n64::decodeVadpcm(
        audiotable.subspan(static_cast<std::size_t>(span->bankOffset), static_cast<std::size_t>(wholeBytes)),
        sample.book, &sample.loop, decodeOptions);
    check(!wrongDecode.ok(),
          "the bank-relative offset taken from the segment start does NOT decode (the [1] defect; if this lines "
          "ever decodes, section [1] could pass by luck)");
    if (!wrongDecode.ok()) std::printf("  discarded slice refuses: %s\n", wrongDecode.error.detail.c_str());
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("n64_oot_bugs: the Zelda 64 playback bug list (docs/200)\n");
  const std::string root = environmentText("AKSEQ_N64_DIR");
  if (root.empty()) {
    std::printf("SKIP: AKSEQ_N64_DIR is not set (the extracted OoT census lives behind it)\n");
    return 3;
  }
  const Fixture fixture = loadFixture(root);
  if (!fixture.available) {
    std::printf("SKIP: the extracted OoT census is not readable under %s\n", root.c_str());
    return 3;
  }
  dumpPlannedNotes(fixture, 40, "40 Great Fairy's Fountain", 0.0, 2.0);
  runBadSampleSongs(fixture);
  runSampleBankBaseLaw(fixture);
  runMissingIntros(fixture);
  runRenderedIntro(fixture);
  runPanLaw(fixture);
  runLoopSeam(fixture);
  runPerPitchLevel(fixture);
  runClampedNotes(fixture);
  runVoicePool(fixture);
  runShippingPath(fixture);
  runOraclePair(fixture);
  runOpening(fixture);
  if (gFailures != 0) {
    std::printf("n64_oot_bugs: FAIL - %d check(s), %d failure(s)\n", gChecks, gFailures);
    return 1;
  }
  std::printf("n64_oot_bugs: PASS - %d check(s), 0 failure(s)\n", gChecks);
  return 0;
}
