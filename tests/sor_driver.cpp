#include "akseq/codec/genesis/sor_driver.h"
#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/hub/document.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/view/piano_roll.h"

#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int checks = 0;
int failures = 0;

void check(bool condition, const std::string& message) {
  ++checks;
  if (!condition) {
    ++failures;
    std::cout << "FAIL: " << message << '\n';
  }
}

std::size_t countNoteEvents(const akseq::driver::ImportedSong& song) {
  std::size_t notes = 0;
  for (const auto& track : song.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) ++notes;
    }
  }
  return notes;
}

struct LaneStats {
  std::size_t notes = 0;
  std::size_t slurs = 0;
  std::size_t volume = 0;
  std::size_t pitchSlides = 0;
  std::size_t sourceSlides = 0;
};

LaneStats laneStats(const akseq::driver::ImportedSong& song) {
  LaneStats stats;
  stats.sourceSlides = song.sequence.sourcePitchSlides.size();
  for (const auto& track : song.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0x80) ++stats.notes;
      if (event.opcode == 0xCC) ++stats.slurs;
      if (event.opcode == 0xA3) ++stats.volume;
      if (event.opcode == 0xA4) ++stats.pitchSlides;
    }
  }
  return stats;
}

std::vector<float> renderPlanLeft(const akseq::driver::ImportedSong& song,
                                  const akseq::play::HubSchedule& plan,
                                  std::size_t frames) {
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 48000;
  config.oversample = 2;
  config.targetDriver = "genesis";
  akseq::play::GenesisRenderer renderer(config, song.bank);
  std::string error;
  check(renderer.configureFromPlan(plan, &error), "lane renderer configures: " + error);
  std::vector<float> left(frames, 0.0f);
  std::vector<float> right(frames, 0.0f);
  for (std::size_t at = 0; at < frames; at += 512) {
    renderer.render(left.data() + at, right.data() + at, std::min<std::size_t>(512, frames - at));
  }
  return left;
}

double sequenceBpm(const akseq::codec::akao::Sequence& seq) {
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0xE8) {
        constexpr double kFreqV1 = 0x43D1;
        constexpr double kClockPer8 = 33868800.0 / 8.0;
        const double periodUnits = 48.0 * 65536.0 * (kFreqV1 / kClockPer8);
        return static_cast<double>(event.operand & 0xFFFF) * 60.0 / periodUnits;
      }
    }
  }
  return 0.0;
}

void testVolumePath(const std::string& label, const akseq::driver::ImportedSong& song) {
  akseq::hub::DocumentProjectionOptions options;
  options.sourceDriver = "genesis";
  const auto projected = akseq::hub::projectDocument(song.sequence, &song.bank, options);
  check(projected.projected, label + " projects to the hub for volume: " + projected.reason);
  if (!projected.projected) return;
  std::size_t volumePoints = 0;
  for (const auto& track : projected.score.tracks) {
    for (const auto& control : track.controls) {
      if (control.param == akseq::hub::HubLevelParam::Volume) ++volumePoints;
    }
  }
  std::cout << label << " hub volume points: " << volumePoints << '\n';
  check(volumePoints > 0, label + " volume changes reach the hub volume lane");
  auto withLane = akseq::play::scheduleFromHub(projected.score);
  auto withoutLane = withLane;
  for (auto& track : withoutLane.tracks) {
    track.controls.erase(
        std::remove_if(track.controls.begin(), track.controls.end(),
                       [](const akseq::hub::HubControlPoint& point) {
                         return point.param == akseq::hub::HubLevelParam::Volume;
                       }),
        track.controls.end());
  }
  constexpr std::size_t frames = 2 * 48000;
  const auto withAudio = renderPlanLeft(song, withLane, frames);
  const auto withoutAudio = renderPlanLeft(song, withoutLane, frames);
  double difference = 0.0;
  double peakDifference = 0.0;
  double energy = 0.0;
  for (std::size_t i = 0; i < frames; ++i) {
    const double delta = std::abs(static_cast<double>(withAudio[i]) -
                                  static_cast<double>(withoutAudio[i]));
    difference += delta;
    peakDifference = std::max(peakDifference, delta);
    energy += static_cast<double>(withAudio[i]) * withAudio[i];
  }
  std::cout << label << " volume render diff: mean=" << difference / frames
            << " peak=" << peakDifference << " rms=" << std::sqrt(energy / frames) << '\n';
  check(std::sqrt(energy / frames) > 1.0e-4, label + " renders audible output for volume");
  check(peakDifference > 1.0e-4, label + " renderer actually applies the hub volume lane");
}

void testPitchSlidePath(const std::string& label, const akseq::driver::ImportedSong& song) {
  akseq::hub::DocumentProjectionOptions options;
  options.sourceDriver = "genesis";
  const auto projected = akseq::hub::projectDocument(song.sequence, &song.bank, options);
  check(projected.projected, label + " projects to the hub for pitch bends: " + projected.reason);
  if (!projected.projected) return;
  std::size_t slidePoints = 0;
  for (std::size_t ti = 0; ti < projected.score.tracks.size(); ++ti) {
    const auto& track = projected.score.tracks[ti];
    slidePoints += track.slides.size();
    if (!track.slides.empty()) {
      std::cout << label << " slide track=" << ti << " count=" << track.slides.size();
      for (std::size_t i = 0; i < std::min<std::size_t>(3, track.slides.size()); ++i) {
        std::cout << " [" << track.slides[i].tick << " dur=" << track.slides[i].durationTicks
                  << " end=" << track.slides[i].endPitch << "]";
      }
      std::cout << '\n';
    }
  }
  std::cout << label << " hub pitch-slide points: " << slidePoints << '\n';
  check(slidePoints > 0, label + " pitch bends reach the hub pitch-slide lane");
  auto withLane = akseq::play::scheduleFromHub(projected.score);
  auto withoutLane = withLane;
  for (auto& track : withoutLane.tracks) track.slides.clear();
  constexpr std::size_t frames = 2 * 48000;
  const auto withAudio = renderPlanLeft(song, withLane, frames);
  const auto withoutAudio = renderPlanLeft(song, withoutLane, frames);
  double difference = 0.0;
  double peakDifference = 0.0;
  double energy = 0.0;
  for (std::size_t i = 0; i < frames; ++i) {
    const double delta = std::abs(static_cast<double>(withAudio[i]) -
                                  static_cast<double>(withoutAudio[i]));
    difference += delta;
    peakDifference = std::max(peakDifference, delta);
    energy += static_cast<double>(withAudio[i]) * withAudio[i];
  }
  std::cout << label << " pitch-slide render diff: mean=" << difference / frames
            << " peak=" << peakDifference << " rms=" << std::sqrt(energy / frames) << '\n';
  check(std::sqrt(energy / frames) > 1.0e-4, label + " renders audible output for pitch bends");
  check(peakDifference > 1.0e-4, label + " renderer actually applies the hub pitch-slide lane");
}

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

void testVgmMatchesRomDriverAudio() {
  namespace fs = std::filesystem;
  struct Case {
    const char* label;
    const char* romRelative;
    int soundId;
    const char* vgmRelative;
  };
  const Case cases[] = {
      {"SoR1 The Street of Rage",
       "1/Bare Knuckle - Ikari no Tekken ~ Streets of Rage (World) (Rev A).md", 0x83,
       "1/01 - The Street of Rage.vgm"},
      {"SoR2 Go Straight", "2/Streets of Rage 2 (USA).md", 0x100,
       "2/02 - Go Straight.vgm"},
  };
  for (const Case& item : cases) {
    const fs::path romPath = fs::path(AKSEQ_SOR_DIR) / item.romRelative;
    const fs::path vgmPath = fs::path(AKSEQ_SOR_DIR) / item.vgmRelative;
    if (!fs::exists(romPath) || !fs::exists(vgmPath)) continue;
    const auto rom = readFile(romPath.string());
    auto game = akseq::codec::genesis::detectSorGame(rom);
    check(game.has_value(), std::string(item.label) + ": ROM detected");
    if (!game.has_value()) continue;
    auto fromRom = akseq::codec::genesis::importSorDriverSound(rom, *game, item.soundId, 4.0);
    akseq::codec::genesis::GenesisImportOptions vgmOptions;
    vgmOptions.maxSeconds = 4.0;
    auto fromVgm = akseq::codec::genesis::importGenesisVgm(readFile(vgmPath.string()), vgmOptions);
    check(fromRom.ok(), std::string(item.label) + ": ROM imports: " + fromRom.error.detail);
    check(fromVgm.ok(), std::string(item.label) + ": VGM imports: " + fromVgm.error.detail);
    if (!fromRom.ok() || !fromVgm.ok()) continue;
    auto projectedRom = [&]() {
      akseq::hub::DocumentProjectionOptions options;
      options.sourceDriver = "genesis";
      return akseq::hub::projectDocument(fromRom.value.sequence, &fromRom.value.bank, options);
    }();
    auto projectedVgm = [&]() {
      akseq::hub::DocumentProjectionOptions options;
      options.sourceDriver = "genesis";
      return akseq::hub::projectDocument(fromVgm.value.sequence, &fromVgm.value.bank, options);
    }();
    check(projectedRom.projected, std::string(item.label) + ": ROM projects: " + projectedRom.reason);
    check(projectedVgm.projected, std::string(item.label) + ": VGM projects: " + projectedVgm.reason);
    if (!projectedRom.projected || !projectedVgm.projected) continue;
    std::size_t vgmSlides = 0;
    for (const auto& track : projectedVgm.score.tracks) vgmSlides += track.slides.size();
    check(vgmSlides > 100,
          std::string(item.label) + ": VGM keeps the driver's fast pitch writes as slides");
    constexpr std::size_t frames = 4 * 48000;
    const auto romAudio =
        renderPlanLeft(fromRom.value, akseq::play::scheduleFromHub(projectedRom.score), frames);
    const auto vgmAudio =
        renderPlanLeft(fromVgm.value, akseq::play::scheduleFromHub(projectedVgm.score), frames);
    const auto rms = [frames](const std::vector<float>& audio) {
      double energy = 0.0;
      for (std::size_t i = 0; i < frames; ++i) energy += double(audio[i]) * audio[i];
      return std::sqrt(energy / static_cast<double>(frames));
    };
    const double romRms = rms(romAudio);
    const double vgmRms = rms(vgmAudio);
    const double relative = std::abs(vgmRms - romRms) / std::max(1.0e-9, romRms);
    std::cout << item.label << " VGM/ROM RMS: " << vgmRms << " / " << romRms
              << " relative=" << relative << " vgmSlides=" << vgmSlides << '\n';
    check(romRms > 1.0e-3 && relative < 0.08,
          std::string(item.label) + ": VGM render matches the original ROM driver render");
  }
}

std::string envValue(const char* name) {
#ifdef _MSC_VER
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) == 0 && value != nullptr) {
    std::string result(value);
    std::free(value);
    return result;
  }
  return {};
#else
  const char* value = std::getenv(name);
  return value != nullptr ? std::string(value) : std::string{};
#endif
}

void testVibratoPath(const std::string& label,
                     const akseq::driver::ImportedSong& song) {
  using namespace akseq::codec::genesis;
  int arms = 0;
  int depths = 0;
  int offs = 0;
  for (std::size_t ti = 0; ti < song.sequence.tracks.size(); ++ti) {
    const auto& track = song.sequence.tracks[ti];
    for (const auto& event : track.events) {
      if (event.opcode == 0xB4) ++arms;
      if (event.opcode == 0xB5) ++depths;
      if (event.opcode == 0xB6) ++offs;
    }
  }
  std::cout << label << " vibrato events: B4=" << arms << " B5=" << depths << " B6=" << offs << '\n';
  check(arms > 0 && depths > 0,
        label + " software LFO reaches AKAO Vibrato/VibratoDepth (and Off where the song turns it off)");
  akseq::hub::DocumentProjectionOptions projection;
  projection.sourceDriver = "genesis";
  const auto projected = akseq::hub::projectDocument(song.sequence, &song.bank, projection);
  check(projected.projected, label + " projects to the hub: " + projected.reason);
  if (!projected.projected) return;
  std::size_t hubVibratos = 0;
  for (const auto& track : projected.score.tracks) hubVibratos += track.vibratos.size();
  std::cout << label << " hub vibrato points: " << hubVibratos << '\n';
  check(hubVibratos > 0, label + " LFO reaches the hub vibrato lane");
  auto withLfo = akseq::play::scheduleFromHub(projected.score);
  auto withoutLfo = withLfo;
  for (auto& track : withoutLfo.tracks) track.vibratos.clear();
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 48000;
  config.oversample = 2;
  config.targetDriver = "genesis";
  constexpr std::size_t frames = 48000;
  auto render = [&](const akseq::play::HubSchedule& plan) {
    akseq::play::GenesisRenderer renderer(config, song.bank);
    std::string error;
    const bool configured = renderer.configureFromPlan(plan, &error);
    check(configured, label + " configures renderer: " + error);
    std::vector<float> left(frames, 0.0f);
    std::vector<float> right(frames, 0.0f);
    for (std::size_t at = 0; configured && at < frames; at += 512) {
      renderer.render(left.data() + at, right.data() + at, std::min<std::size_t>(512, frames - at));
    }
    return left;
  };
  const auto a = render(withLfo);
  const auto b = render(withoutLfo);
  double difference = 0.0;
  double peakDifference = 0.0;
  double energy = 0.0;
  for (std::size_t i = 0; i < frames; ++i) {
    difference += std::abs(static_cast<double>(a[i]) - b[i]);
    peakDifference = std::max(peakDifference, std::abs(static_cast<double>(a[i]) - b[i]));
    energy += static_cast<double>(a[i]) * a[i];
  }
  difference /= static_cast<double>(frames);
  std::cout << label << " render with/without vibrato: meanDiff=" << difference
            << " peakDiff=" << peakDifference << " rms=" << std::sqrt(energy / frames) << '\n';
  check(std::sqrt(energy / frames) > 1.0e-4, label + " renders audible output");
  check(peakDifference > 1.0e-4, label + " renderer actually applies hub vibrato");
}

void testHardwareLfoRenderer() {
  using namespace akseq;
  auto makeBank = [](bool lfo) {
    play::AkaoBank bank;
    bank.articulations.resize(1);
    bank.articulations[0].unityKey = 69;
    config::GenesisPatch row;
    row.kind = config::GenesisVoiceKind::Fm;
    row.hasFm = true;
    row.sourceChannel = 0;
    config::FmPatch& p = row.fm;
    p.algorithm = 0;
    p.feedback = 0;
    p.lfoEnabled = lfo;
    p.lfoRate = 5;  // 9.23 Hz
    p.pms = lfo ? 7 : 0;
    p.ams = 0;
    for (int i = 0; i < 4; ++i) {
      p.operators[i].mul = 1;
      p.operators[i].detune = 0;
      p.operators[i].attackRate = 31;
      p.operators[i].decayRate = 0;
      p.operators[i].sustainRate = 0;
      p.operators[i].sustainLevel = 0;
      p.operators[i].releaseRate = 15;
      p.operators[i].totalLevel = i == 3 ? 0 : 127;
    }
    bank.genesisPatches.push_back(row);
    bank.programMap = {0};
    return bank;
  };
  auto makePlan = []() {
    play::HubSchedule plan;
    plan.sourceDriver = "genesis";
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 192;
    hub::HubTempoPoint tempo;
    tempo.tick = 0;
    tempo.bpm = 120.0;
    plan.tempoMap.push_back(tempo);
    play::ScheduleTrack track;
    track.id = 0;
    track.name = "FM";
    track.voiceKind = "FM";
    play::ScheduleNote note;
    note.track = 0;
    note.startTick = 0;
    note.durationTicks = 192;
    note.pitch = 69.0;
    note.velocity = 1.0;
    note.program = 0;
    track.notes.push_back(note);
    plan.tracks.push_back(track);
    return plan;
  };
  auto render = [&](bool lfo) {
    play::GenesisRendererConfig config;
    config.sampleRate = 48000;
    config.oversample = 2;
    config.targetDriver = "genesis";
    const auto bank = makeBank(lfo);
    play::GenesisRenderer renderer(config, bank);
    std::string error;
    check(renderer.configureFromPlan(makePlan(), &error), "hardware LFO renderer configures: " + error);
    constexpr std::size_t frames = 72000;
    std::vector<float> left(frames, 0.0f);
    std::vector<float> right(frames, 0.0f);
    for (std::size_t at = 0; at < frames; at += 512) {
      renderer.render(left.data() + at, right.data() + at, std::min<std::size_t>(512, frames - at));
    }
    return left;
  };
  auto frequencyRatio = [](const std::vector<float>& audio) {
    double low = 1e9;
    double high = 0.0;
    constexpr std::size_t start = 9600;  // skip the attack
    constexpr std::size_t window = 2048;
    for (std::size_t at = start; at + window <= audio.size(); at += window) {
      int crossings = 0;
      for (std::size_t i = at + 1; i < at + window; ++i) {
        if (audio[i - 1] <= 0.0f && audio[i] > 0.0f) ++crossings;
      }
      if (crossings < 4) continue;
      const double hz = static_cast<double>(crossings) * 48000.0 / static_cast<double>(window);
      low = std::min(low, hz);
      high = std::max(high, hz);
    }
    return low > 0.0 ? high / low : 0.0;
  };
  const double offRatio = frequencyRatio(render(false));
  const double onRatio = frequencyRatio(render(true));
  std::cout << "hardware LFO frequency window ratio: off=" << offRatio << " on=" << onRatio << '\n';
  check(offRatio > 0.0 && offRatio < 1.08, "fixed-pitch FM renderer is steady without hardware LFO");
  check(onRatio > offRatio * 1.05, "YM2612 hardware LFO phase advances and modulates pitch");
}

}  // namespace

int main() {
  const std::string dir = AKSEQ_SOR_DIR;
  const std::string sor1Path =
      dir + "/1/Bare Knuckle - Ikari no Tekken ~ Streets of Rage (World) (Rev A).md";
  const std::string sor2Path = dir + "/2/Streets of Rage 2 (USA).md";
  const std::string sor3Path = dir + "/3/Streets of Rage 3 (USA).md";
  const auto sor1 = readFile(sor1Path);
  if (sor1.empty()) {
    std::cout << "SKIP: SoR1 ROM not present at " << sor1Path << '\n';
  } else {
    using namespace akseq::codec::genesis;
    check(isSor1Rom(sor1), "SoR1 ROM is detected by its MUCOM 68000 driver signature");
    check(detectSorGame(sor1) == SorGame::Sor1, "detectSorGame identifies SoR1");
    auto musicIds = sorDriverMusicIds(SorGame::Sor1);
    auto sfxIds = sorDriverSfxIds(SorGame::Sor1);
    check(musicIds.size() == 17, "SoR1 exposes 17 music IDs (0x81..0x91)");
    check(sfxIds.size() == 60, "SoR1 exposes 48 FM/PSG SFX + 12 Z80 DAC effects (0xA0..0xDB)");

    SorDriverRunReport report;
    auto imported = importSor1DriverSound(sor1, 0x81, 4.0, &report);
    check(imported.ok(), "SoR1 music 0x81 runs from the original driver: " + imported.error.detail);
    if (imported.ok()) {
      std::cout << "SoR1 0x81: updates=" << report.updates
                << " fm=" << report.fmRegisterWrites << " psg=" << report.psgRegisterWrites
                << " dac=" << report.dacTriggers << " lfo=" << report.lfoEvents
                << " tracks=" << imported.value.sequence.tracks.size() << '\n';
      for (std::size_t ti = 0; ti < imported.value.sequence.tracks.size(); ++ti) {
        const auto& track = imported.value.sequence.tracks[ti];
        int vibrato = 0;
        int notes = 0;
        for (const auto& event : track.events) {
          if (event.opcode == 0xB4) ++vibrato;
          if (event.opcode == 0x80) ++notes;
        }
        std::cout << "  track " << ti << ": events=" << track.events.size()
                  << " notes=" << notes << " vibratoArms=" << vibrato << '\n';
      }
      check(report.completed && report.updates == 240, "SoR1 driver ran 240 VBlank updates");
      check(report.fmRegisterWrites > 100 && report.psgRegisterWrites > 0,
            "SoR1 driver emitted YM2612 and PSG register writes");
      const std::size_t notes = countNoteEvents(imported.value);
      check(notes > 0 && imported.value.sequence.noteCount == notes,
            "SoR1 imported sequence reports its live note count to the editor");
    }
    SorDriverRunReport sfxReport;
    SorDriverRunReport lfoReport;
    auto lfoSong = importSor1DriverSound(sor1, 0x84, 4.0, &lfoReport);
    check(lfoSong.ok(), "SoR1 music 0x84 runs from the original driver: " + lfoSong.error.detail);
    if (lfoSong.ok()) {
      std::cout << "SoR1 0x84: lfo=" << lfoReport.lfoEvents
                << " tracks=" << lfoSong.value.sequence.tracks.size() << '\n';
      const LaneStats stats = laneStats(lfoSong.value);
      std::cout << "SoR1 0x84 lanes: notes=" << stats.notes << " slurs=" << stats.slurs
                << " volume=" << stats.volume << " slideEvents=" << stats.pitchSlides
                << " sourceSlides=" << stats.sourceSlides << '\n';
      check(lfoReport.lfoEvents > 0, "SoR1 0x84 software LFO commands were observed");
      testVibratoPath("SoR1 0x84", lfoSong.value);
      testVolumePath("SoR1 0x84", lfoSong.value);
      int arms = 0;
      int depths = 0;
      int offs = 0;
      for (const auto& track : lfoSong.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xB4) ++arms;
          if (event.opcode == 0xB5) ++depths;
          if (event.opcode == 0xB6) ++offs;
        }
      }
      std::cout << "SoR1 0x84 lanes: B4=" << arms << " B5=" << depths << " B6=" << offs << '\n';
      check(arms > 0 && depths > 0 && offs > 0,
            "SoR1 software LFO becomes AKAO Vibrato / VibratoDepth / VibratoOff events");
      akseq::hub::DocumentProjectionOptions projectionOptions;
      projectionOptions.sourceDriver = "genesis";
      const auto projected =
          akseq::hub::projectDocument(lfoSong.value.sequence, &lfoSong.value.bank, projectionOptions);
      check(projected.projected, "SoR1 0x84 projects to the hub: " + projected.reason);
      if (projected.projected) {
        std::size_t hubVibratos = 0;
        for (const auto& track : projected.score.tracks) hubVibratos += track.vibratos.size();
        std::cout << "SoR1 0x84 hub vibrato points: " << hubVibratos << '\n';
        check(hubVibratos > 0, "SoR1 software LFO reaches the hub's vibrato lane");
        const auto plan = akseq::play::scheduleFromHub(projected.score);
        akseq::play::GenesisRendererConfig config;
        config.sampleRate = 48000;
        config.oversample = 2;
        config.targetDriver = "genesis";
        akseq::play::GenesisRenderer renderer(config, lfoSong.value.bank);
        std::string error;
        check(renderer.configureFromPlan(plan, &error),
              "SoR1 0x84 configures the Genesis renderer: " + error);
        constexpr std::size_t frames = 2 * 48000;
        std::vector<float> left(frames, 0.0f);
        std::vector<float> right(frames, 0.0f);
        for (std::size_t at = 0; at < frames; at += 512) {
          const std::size_t chunk = std::min<std::size_t>(512, frames - at);
          renderer.render(left.data() + at, right.data() + at, chunk);
        }
        double energy = 0.0;
        bool finite = true;
        for (std::size_t i = 0; i < frames; ++i) {
          finite = finite && std::isfinite(left[i]) && std::isfinite(right[i]);
          energy += static_cast<double>(left[i]) * left[i];
        }
        const double rms = std::sqrt(energy / static_cast<double>(frames));
        std::cout << "SoR1 0x84 render: rms=" << rms << " finite=" << finite << '\n';
        check(finite && rms > 1.0e-4, "SoR1 0x84 renders finite audible output");
      }
    }
    SorDriverRunReport bendReport;
    auto bendSong = importSor1DriverSound(sor1, 0x83, 4.0, &bendReport);
    check(bendSong.ok(), "SoR1 music 0x83 runs from the original driver: " + bendSong.error.detail);
    if (bendSong.ok()) {
      const LaneStats stats = laneStats(bendSong.value);
      std::cout << "SoR1 0x83 lanes: notes=" << stats.notes << " slurs=" << stats.slurs
                << " volume=" << stats.volume << " slideEvents=" << stats.pitchSlides
                << " sourceSlides=" << stats.sourceSlides << '\n';
      for (std::size_t ti = 0; ti < bendSong.value.sequence.tracks.size(); ++ti) {
        std::size_t onTrack = 0;
        for (const auto& slide : bendSong.value.sequence.sourcePitchSlides) {
          if (slide.track == ti) ++onTrack;
        }
        if (onTrack > 0) {
          std::cout << "SoR1 0x83 source slides track=" << ti << " count=" << onTrack << '\n';
        }
      }
      testPitchSlidePath("SoR1 0x83", bendSong.value);
      akseq::view::PianoRollOptions rollOptions;
      rollOptions.targetWidth = 1200.0;
      rollOptions.track = 4;
      const auto layout =
          akseq::view::buildPianoRollLayout(bendSong.value.sequence, rollOptions);
      std::size_t bentNotes = 0;
      std::size_t visibleBends = 0;
      for (const auto& note : layout.notes) {
        if (note.pitchSlides.empty()) continue;
        ++bentNotes;
        for (const auto& slide : note.pitchSlides) {
          if (std::abs(slide.semitones) > 0) ++visibleBends;
        }
      }
      std::cout << "SoR1 0x83 piano roll: bentNotes=" << bentNotes
                << " visibleBends=" << visibleBends << '\n';
      check(bentNotes > 0 && visibleBends > 0,
            "SoR1 0x83 source pitch slides are drawn as bent piano-roll notes");
    }
    auto sfx = importSor1DriverSound(sor1, 0xA0, 1.0, &sfxReport);
    check(sfx.ok(), "SoR1 FM/PSG SFX 0xA0 runs from the original driver: " + sfx.error.detail);
    if (sfx.ok()) {
      std::cout << "SoR1 0xA0: updates=" << sfxReport.updates
                << " fm=" << sfxReport.fmRegisterWrites << " psg=" << sfxReport.psgRegisterWrites
                << " tracks=" << sfx.value.sequence.tracks.size() << '\n';
      check(sfxReport.fmRegisterWrites + sfxReport.psgRegisterWrites > 0,
            "SoR1 SFX 0xA0 emitted chip writes");
      testPitchSlidePath("SoR1 SFX 0xA0", sfx.value);
    }
    SorDriverRunReport dacReport;
    auto dac = importSor1DriverSound(sor1, 0xD0, 1.0, &dacReport);
    check(dac.ok(), "SoR1 Z80 DAC SFX 0xD0 runs from the original driver: " + dac.error.detail);
    if (dac.ok()) {
      std::cout << "SoR1 0xD0: triggers=" << dacReport.dacTriggers
                << " samples=" << dacReport.dacSamples
                << " tracks=" << dac.value.sequence.tracks.size() << '\n';
      check(dacReport.dacTriggers == 1, "SoR1 0xD0 triggers exactly one Z80 sample");
      check(dacReport.dacSamples == 1, "SoR1 0xD0 decodes one real sample row");
    }
    {
      auto slow1 = importSor1DriverSound(sor1, 0x81, 20.0);
      auto fast1 = importSor1DriverSound(sor1, 0x83, 20.0);
      if (slow1.ok() && fast1.ok()) {
        const double b1 = sequenceBpm(slow1.value.sequence);
        const double b2 = sequenceBpm(fast1.value.sequence);
        std::cout << "SoR1 BPMs: 0x81=" << b1 << " 0x83=" << b2 << '\n';
        check(b1 >= 70.0 && b1 <= 200.0 && b2 >= 70.0 && b2 <= 200.0,
              "SoR1 BPMs are in realistic range (not hardcoded 300)");
        check(std::abs(b1 - b2) > 10.0, "SoR1 0x81 and 0x83 have distinct BPMs");
      }
    }
  }
  const auto sor2 = readFile(sor2Path);
  if (sor2.empty()) {
    std::cout << "SKIP: SoR2 ROM not present at " << sor2Path << '\n';
  } else {
    using namespace akseq::codec::genesis;
    check(isSor2Rom(sor2), "SoR2 ROM is detected by its Mucom-MD 0.85 driver marker");
    check(detectSorGame(sor2) == SorGame::Sor2, "detectSorGame identifies SoR2");
    check(sorDriverMusicIds(SorGame::Sor2).size() == 26,
          "SoR2 exposes 26 playable music commands (0x100..0x11B minus empty 0x10C/0x110)");
    check(sorDriverSfxIds(SorGame::Sor2).size() == 107,
          "SoR2 exposes its DAC, FM and PSG SFX command rows");
    SorDriverRunReport report;
    auto imported = importSor2DriverSound(sor2, 0x100, 4.0, &report);
    std::cout << "SoR2 0x100 run: updates=" << report.updates
              << " fm=" << report.fmRegisterWrites << " psg=" << report.psgRegisterWrites
              << " dac=" << report.dacTriggers << " lfo=" << report.lfoEvents
              << " captured=" << report.capturedSamples << '\n';
    check(imported.ok(), "SoR2 music 0x100 runs from the original driver: " + imported.error.detail);
    if (imported.ok()) {
      const std::size_t notes = countNoteEvents(imported.value);
      check(notes > 0 && imported.value.sequence.noteCount == notes,
            "SoR2 imported sequence reports its live note count to the editor");
      testVolumePath("SoR2 0x100", imported.value);
      const LaneStats stats = laneStats(imported.value);
      std::cout << "SoR2 0x100 lanes: notes=" << stats.notes << " slurs=" << stats.slurs
                << " volume=" << stats.volume << " slideEvents=" << stats.pitchSlides
                << " sourceSlides=" << stats.sourceSlides << '\n';
      std::cout << "SoR2 0x100: updates=" << report.updates
                << " fm=" << report.fmRegisterWrites << " psg=" << report.psgRegisterWrites
                << " dac=" << report.dacTriggers << " lfo=" << report.lfoEvents
                << " tracks=" << imported.value.sequence.tracks.size() << '\n';
      check(report.updates == 240, "SoR2 driver ran 240 VBlank updates");
      check(report.fmRegisterWrites > 100 && report.psgRegisterWrites > 0,
            "SoR2 driver emitted YM2612 and PSG register writes");
      check(!imported.value.sequence.tracks.empty(), "SoR2 music decodes to playable tracks");
      testVibratoPath("SoR2 0x100", imported.value);
      testPitchSlidePath("SoR2 0x100", imported.value);
    }
    SorDriverRunReport bend2Report;
    auto bend2 = importSor2DriverSound(sor2, 0x104, 4.0, &bend2Report);
    check(bend2.ok(), "SoR2 music 0x104 runs from the original driver: " + bend2.error.detail);
    if (bend2.ok()) {
      testPitchSlidePath("SoR2 0x104", bend2.value);
    }
    {
      auto slow2 = importSor2DriverSound(sor2, 0x10B, 20.0);
      auto fast2 = importSor2DriverSound(sor2, 0x103, 20.0);
      if (slow2.ok() && fast2.ok()) {
        const double b1 = sequenceBpm(slow2.value.sequence);
        const double b2 = sequenceBpm(fast2.value.sequence);
        std::cout << "SoR2 BPMs: 0x10B=" << b1 << " 0x103=" << b2 << '\n';
        check(b1 >= 70.0 && b1 <= 200.0 && b2 >= 70.0 && b2 <= 200.0,
              "SoR2 BPMs are in realistic range (not hardcoded 300)");
        check(std::abs(b1 - b2) > 5.0, "SoR2 0x10B and 0x103 have distinct BPMs");
      }
    }
    SorDriverRunReport fmReport;
    auto fm = importSor2DriverSound(sor2, 0x420, 1.0, &fmReport);
    check(fm.ok(), "SoR2 FM SFX 0x420 runs: " + fm.error.detail);
    if (fm.ok()) {
      std::cout << "SoR2 0x420: fm=" << fmReport.fmRegisterWrites
                << " psg=" << fmReport.psgRegisterWrites
                << " tracks=" << fm.value.sequence.tracks.size() << '\n';
      check(fmReport.fmRegisterWrites + fmReport.psgRegisterWrites > 0,
            "SoR2 FM SFX 0x420 emitted chip writes");
    }
    SorDriverRunReport dacReport;
    auto dac = importSor2DriverSound(sor2, 0x208, 1.0, &dacReport);
    check(dac.ok(), "SoR2 DAC SFX 0x208 runs: " + dac.error.detail);
    if (dac.ok()) {
      std::cout << "SoR2 0x208: triggers=" << dacReport.dacTriggers
                << " samples=" << dacReport.dacSamples
                << " tracks=" << dac.value.sequence.tracks.size() << '\n';
      check(dacReport.dacTriggers >= 1 && dacReport.dacSamples >= 1,
            "SoR2 DAC SFX 0x208 maps a whole game sample");
    }
    SorDriverRunReport psgReport;
    auto psg = importSor2DriverSound(sor2, 0x74C, 1.0, &psgReport);
    check(psg.ok(), "SoR2 PSG SFX 0x74C runs: " + psg.error.detail);
    if (psg.ok()) {
      std::cout << "SoR2 0x74C: fm=" << psgReport.fmRegisterWrites
                << " psg=" << psgReport.psgRegisterWrites
                << " tracks=" << psg.value.sequence.tracks.size() << '\n';
      check(psgReport.fmRegisterWrites + psgReport.psgRegisterWrites > 0,
            "SoR2 PSG SFX 0x74C emitted chip writes");
    }
  }
  const auto sor3 = readFile(sor3Path);
  if (sor3.empty()) {
    std::cout << "SKIP: SoR3 ROM not present at " << sor3Path << '\n';
  } else {
    using namespace akseq::codec::genesis;
    check(isSor3Rom(sor3), "SoR3 ROM is detected by its Ancient Music Driver marker");
    check(detectSorGame(sor3) == SorGame::Sor3, "detectSorGame identifies SoR3");
    check(sorDriverMusicIds(SorGame::Sor3).size() == 36,
          "SoR3 exposes 36 music commands (0x100..0x123)");
    check(sorDriverSfxIds(SorGame::Sor3).size() == 136,
          "SoR3 exposes its DAC, 0x300 and 0x400 SFX command rows");
    SorDriverRunReport report;
    auto imported = importSor3DriverSound(sor3, 0x100, 4.0, &report);
    std::cout << "SoR3 0x100 run: updates=" << report.updates
              << " fm=" << report.fmRegisterWrites << " psg=" << report.psgRegisterWrites
              << " lfo=" << report.lfoEvents << '\n';
    check(imported.ok(), "SoR3 music 0x100 runs from the original driver: " + imported.error.detail);
    if (imported.ok()) {
      const std::size_t notes = countNoteEvents(imported.value);
      check(notes > 0 && imported.value.sequence.noteCount == notes,
            "SoR3 imported sequence reports its live note count to the editor");
      std::cout << "SoR3 0x100: tracks=" << imported.value.sequence.tracks.size() << '\n';
      testPitchSlidePath("SoR3 0x100", imported.value);
      const LaneStats stats = laneStats(imported.value);
      std::cout << "SoR3 0x100 lanes: notes=" << stats.notes << " slurs=" << stats.slurs
                << " volume=" << stats.volume << " slideEvents=" << stats.pitchSlides
                << " sourceSlides=" << stats.sourceSlides << '\n';
      check(report.updates == 240, "SoR3 driver ran 240 ticks (60 Hz for 4 s)");
      check(report.fmRegisterWrites > 100 && report.psgRegisterWrites > 0,
            "SoR3 driver emitted YM2612 and PSG register writes");
      std::size_t validFmPatches = 0;
      for (const auto& patch : imported.value.bank.genesisPatches) {
        if (!patch.hasFm) continue;
        bool carrierAr = false;
        for (const auto& op : patch.fm.operators) {
          if (op.attackRate > 0) carrierAr = true;
        }
        if (carrierAr) ++validFmPatches;
      }
      std::cout << "SoR3 0x100 validFmPatches=" << validFmPatches << '\n';
      check(validFmPatches > 0, "SoR3 0x100 preserved frame-0 FM patches (attackRate > 0)");
    }
    SorDriverRunReport loopReport;
    auto loopSong = importSor3DriverSound(sor3, 0x100, 155.0, &loopReport);
    check(loopSong.ok() && loopReport.looped,
          "SoR3 music 0x100 captures its full-song loop by 155 s");
    if (loopSong.ok() && loopReport.looped) {
      int loopStarts = 0;
      int loopAgains = 0;
      for (const auto& track : loopSong.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xC8) ++loopStarts;
          if (event.opcode == 0xCA) ++loopAgains;
        }
      }
      std::cout << "SoR3 0x100 loop: start=" << loopReport.loopStartSample
                << " end=" << loopReport.loopEndSample
                << " LoopStart=" << loopStarts << " LoopAgain=" << loopAgains << '\n';
      check(loopStarts > 0 && loopAgains > 0,
            "SoR3 full-song loop reaches the AKAO LoopStart/LoopAgain events");
    }
    SorDriverRunReport lfoReport;
    auto lfoSong = importSor3DriverSound(sor3, 0x101, 4.0, &lfoReport);
    check(lfoSong.ok(), "SoR3 music 0x101 runs from the original driver: " + lfoSong.error.detail);
    if (lfoSong.ok()) {
      const LaneStats stats = laneStats(lfoSong.value);
      std::size_t validFmPatches = 0;
      for (const auto& patch : lfoSong.value.bank.genesisPatches) {
        if (!patch.hasFm) continue;
        bool hasAr = false;
        for (const auto& op : patch.fm.operators) {
          if (op.attackRate > 0) hasAr = true;
        }
        if (hasAr) ++validFmPatches;
      }
      std::size_t panEvents = 0;
      for (const auto& track : lfoSong.value.sequence.tracks) {
        for (const auto& ev : track.events) {
          if (ev.opcode == 0xAA) ++panEvents;
        }
      }
      std::cout << "SoR3 0x101 lanes: notes=" << stats.notes << " slurs=" << stats.slurs
                << " volume=" << stats.volume << " pan=" << panEvents
                << " validFmPatches=" << validFmPatches
                << " slideEvents=" << stats.pitchSlides
                << " sourceSlides=" << stats.sourceSlides << '\n';
      check(validFmPatches > 0, "SoR3 0x101 preserved frame-0 FM patches (attackRate > 0)");
      check(panEvents > 0, "SoR3 0x101 emitted FM Pan events");
      testPitchSlidePath("SoR3 0x101", lfoSong.value);
      testVolumePath("SoR3 0x101", lfoSong.value);
    }
    {
      SorDriverRunReport panReport;
      auto panSong = importSor3DriverSound(sor3, 0x102, 4.0, &panReport);
      check(panSong.ok(), "SoR3 music 0x102 runs from the original driver: " + panSong.error.detail);
      if (panSong.ok()) {
        std::size_t panEvents = 0;
        for (const auto& track : panSong.value.sequence.tracks) {
          for (const auto& ev : track.events) {
            if (ev.opcode == 0xAA) ++panEvents;
          }
        }
        std::cout << "SoR3 0x102: pan=" << panEvents << " dacTriggers=" << panReport.dacTriggers
                  << " dacSamples=" << panReport.dacSamples << '\n';
        check(panEvents > 0, "SoR3 0x102 emits FM Pan automation");
        check(panReport.dacTriggers > 0 && panReport.dacSamples > 0,
              "SoR3 0x102 captures DAC triggers and samples");
      }
    }
    SorDriverRunReport vib3Report;
    auto vib3Song = importSor3DriverSound(sor3, 0x115, 4.0, &vib3Report);
    check(vib3Song.ok(), "SoR3 music 0x115 runs from the original driver: " + vib3Song.error.detail);
    if (vib3Song.ok()) {
      std::cout << "SoR3 0x115: lfo=" << vib3Report.lfoEvents
                << " tracks=" << vib3Song.value.sequence.tracks.size() << '\n';
      check(vib3Report.lfoEvents > 0, "SoR3 0x115 true software LFO commands were observed");
      testVibratoPath("SoR3 0x115", vib3Song.value);
      testPitchSlidePath("SoR3 0x115", vib3Song.value);
    }
    {
      auto s3a = importSor3DriverSound(sor3, 0x100, 20.0);
      auto s3b = importSor3DriverSound(sor3, 0x10D, 20.0);
      if (s3a.ok() && s3b.ok()) {
        const double b1 = sequenceBpm(s3a.value.sequence);
        const double b2 = sequenceBpm(s3b.value.sequence);
        std::cout << "SoR3 BPMs: 0x100=" << b1 << " 0x10D=" << b2 << '\n';
        check(b1 >= 70.0 && b1 <= 200.0 && b2 >= 70.0 && b2 <= 200.0,
              "SoR3 BPMs are in realistic range (not hardcoded 300)");
      }
    }
    SorDriverRunReport sfxReport;
    auto sfx = importSor3DriverSound(sor3, 0x340, 1.0, &sfxReport);
    check(sfx.ok(), "SoR3 SFX 0x340 runs: " + sfx.error.detail);
    if (sfx.ok()) {
      std::cout << "SoR3 0x340: fm=" << sfxReport.fmRegisterWrites
                << " psg=" << sfxReport.psgRegisterWrites
                << " tracks=" << sfx.value.sequence.tracks.size() << '\n';
      check(sfxReport.fmRegisterWrites + sfxReport.psgRegisterWrites > 0,
            "SoR3 SFX 0x340 emitted chip writes");
    }
    SorDriverRunReport sfx400Report;
    auto sfx400 = importSor3DriverSound(sor3, 0x4A0, 1.0, &sfx400Report);
    check(sfx400.ok(), "SoR3 SFX 0x4A0 runs: " + sfx400.error.detail);
    if (sfx400.ok()) {
      std::cout << "SoR3 0x4A0: fm=" << sfx400Report.fmRegisterWrites
                << " psg=" << sfx400Report.psgRegisterWrites
                << " tracks=" << sfx400.value.sequence.tracks.size() << '\n';
      check(sfx400Report.fmRegisterWrites + sfx400Report.psgRegisterWrites > 0,
            "SoR3 SFX 0x4A0 emitted chip writes");
    }
    SorDriverRunReport dacReport;
    auto dac = importSor3DriverSound(sor3, 0x202, 1.0, &dacReport);
    std::cout << "SoR3 0x202 run: fm=" << dacReport.fmRegisterWrites
              << " psg=" << dacReport.psgRegisterWrites
              << " dacTriggers=" << dacReport.dacTriggers
              << " dacWrites=" << dacReport.dacRegisterWrites << '\n';
    check(dac.ok(), "SoR3 DAC SFX 0x202 runs: " + dac.error.detail);
    if (dac.ok()) {
      check(dacReport.dacTriggers >= 1, "SoR3 DAC SFX 0x202 reaches the Z80 sample loader");
      check(dacReport.dacSamples >= 1, "SoR3 DAC SFX 0x202 decodes a real PCM sample row");
      check(dacReport.dacRegisterWrites > 100, "SoR3 Z80 played the DAC sample through register 0x2A");
      bool dacRateOk = false;
      for (const auto& pcm : dac.value.bank.sourcePcm) {
        if (!pcm.pcm.empty() && pcm.sampleRate == 10000u) dacRateOk = true;
      }
      check(dacRateOk, "SoR3 DAC sample rate is 10000 Hz (not 10500 Hz)");
    }
  }
  const std::string sweepMode = envValue("AKSEQ_SOR_SWEEP");
  testHardwareLfoRenderer();
  if (!sweepMode.empty()) {
    using namespace akseq::codec::genesis;
    struct RomFile {
      SorGame game;
      std::vector<std::uint8_t> rom;
    };
    const std::vector<RomFile> roms{{SorGame::Sor1, sor1}, {SorGame::Sor2, sor2}, {SorGame::Sor3, sor3}};
    const std::string& mode = sweepMode;
    int passed = 0;
    int total = 0;
    for (const RomFile& entry : roms) {
      if (entry.rom.empty()) continue;
      const auto music = sorDriverMusicIds(entry.game);
      const auto sfx = sorDriverSfxIds(entry.game);
      const bool musicMode = mode == "music";
      const auto& ids = musicMode ? music : sfx;
      for (int id : ids) {
        ++total;
        SorDriverRunReport report;
        auto imported = importSorDriverSound(entry.rom, entry.game, id, musicMode ? 4.0 : 1.0, &report);
        std::size_t notes = 0;
        if (imported.ok()) {
          for (const auto& track : imported.value.sequence.tracks) {
            for (const auto& event : track.events) {
              if (event.opcode == 0x80) ++notes;
            }
          }
        }
        const int gameNumber = static_cast<int>(entry.game);
        const LaneStats stats = imported.ok() ? laneStats(imported.value) : LaneStats{};
        std::cout << "sweep game=" << gameNumber << " id=0x" << std::hex << id << std::dec
                  << " ok=" << (imported.ok() ? 1 : 0) << " notes=" << notes
                  << " tracks=" << (imported.ok() ? imported.value.sequence.tracks.size() : 0)
                  << " lfo=" << report.lfoEvents << " dac=" << report.dacTriggers
                  << " volume=" << stats.volume << " bends=" << stats.sourceSlides
                  << " loop=" << (report.looped ? 1 : 0) << " loopSamples="
                  << (report.loopEndSample - report.loopStartSample);
        if (!imported.ok()) {
          std::cout << " error=\"" << imported.error.detail << "\"";
        } else if (notes > 0 || report.dacTriggers > 0) {
          ++passed;
        }
        std::cout << '\n';
      }
    }
    std::cout << "sweep: " << passed << " / " << total << " ids produced notes or samples\n";
  }
  const std::string loopProbe = envValue("AKSEQ_SOR_LOOP");
  if (!loopProbe.empty()) {
    using namespace akseq::codec::genesis;
    const double seconds = std::max(1.0, std::atof(loopProbe.c_str()));
    const std::vector<std::pair<SorGame, std::vector<std::uint8_t>>> roms{
        {SorGame::Sor1, sor1}, {SorGame::Sor2, sor2}, {SorGame::Sor3, sor3}};
    for (const auto& [game, rom] : roms) {
      if (rom.empty()) continue;
      const auto ids = sorDriverMusicIds(game);
      if (ids.empty()) continue;
      SorDriverRunReport report;
      auto imported = importSorDriverSound(rom, game, ids.front(), seconds, &report);
      std::cout << "loop probe game=" << static_cast<int>(game) << " id=0x" << std::hex
                << ids.front() << std::dec << " ok=" << (imported.ok() ? 1 : 0)
                << " looped=" << (report.looped ? 1 : 0) << " start=" << report.loopStartSample
                << " end=" << report.loopEndSample
                << " length=" << (report.loopEndSample - report.loopStartSample)
                << " updates=" << report.updates << '\n';
    }
  }
  testVgmMatchesRomDriverAudio();
  std::cout << "sor_driver: " << (checks - failures) << " / " << checks << " checks passed\n";
  return failures == 0 ? 0 : 1;
}
