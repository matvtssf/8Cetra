// Akao Sequencer — Factor 5 MusyX (Rogue Squadron N64) input driver checks.
//
// The synthetic container test runs without game data. The retail-ROM half is fixture-gated through
// AKSEQ_ROGUE_ROM and is the only place the full 97-song / 128-SFX / 165-sample corpus is measured.
#include "akseq/codec/n64/musyx.h"
#include "akseq/driver/driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/n64_renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace {
int checks = 0;
int failures = 0;

void check(bool ok, const std::string& what) {
  ++checks;
  if (ok) return;
  ++failures;
  std::printf("FAIL n64_musyx: %s\n", what.c_str());
}

std::vector<std::uint8_t> readFile(const char* path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(f), {});
}

void put32(std::vector<std::uint8_t>& b, std::size_t o, std::uint32_t v) {
  b[o] = static_cast<std::uint8_t>(v >> 24);
  b[o + 1] = static_cast<std::uint8_t>(v >> 16);
  b[o + 2] = static_cast<std::uint8_t>(v >> 8);
  b[o + 3] = static_cast<std::uint8_t>(v);
}
void put16(std::vector<std::uint8_t>& b, std::size_t o, std::uint16_t v) {
  b[o] = static_cast<std::uint8_t>(v >> 8);
  b[o + 1] = static_cast<std::uint8_t>(v);
}
void putName(std::vector<std::uint8_t>& b, std::size_t o, const char* name) {
  for (std::size_t i = 0; name[i] != 0 && i < 16; ++i) b[o + i] = static_cast<std::uint8_t>(name[i]);
}

// A tiny cartridge with the Rogue asset envelope and one of each MusyX file. No game bytes: one
// ADPCM frame (256-byte zero coefficient book), one VIBRATO/StartSample/SetAdsr macro, one sample
// map, one group program, one _SNG track with two notes and one direct SFX.
std::vector<std::uint8_t> syntheticRom() {
  auto song = std::vector<std::uint8_t>(0x200, 0);
  put32(song, 0, 0x20);
  put32(song, 4, 0x140);
  put32(song, 8, 0x100);
  put32(song, 12, 0);
  put32(song, 0x10, 120);
  put32(song, 0x14, 0);
  put32(song, 0x20, 0x120);
  song[0x100] = 0;
  put32(song, 0x120, 0);               // region start tick
  song[0x124] = 0xFF;                  // keep setup program
  song[0x125] = 0xFF;                  // keep setup volume
  put16(song, 0x128, 0);               // region 0
  put32(song, 0x12C, 384);             // loop end marker
  put16(song, 0x134, 0xFFFE);
  put16(song, 0x136, 0);               // loop to tick 0
  put32(song, 0x140, 0x160);
  {
    const std::size_t e = 0x160 + 0x0E;
    put16(song, e, 0); put16(song, e + 2, 192); song[e + 4] = 60; song[e + 5] = 100;
    put16(song, e + 6, 192); put16(song, e + 8, 192); song[e + 10] = 62; song[e + 11] = 100;
    put16(song, e + 12, 0xFFFF);
  }
  auto sdir = std::vector<std::uint8_t>(0x30, 0);
  put16(sdir, 0, 1);
  put32(sdir, 4, 0);
  sdir[8] = 60;
  put16(sdir, 10, 22050);
  put32(sdir, 12, 64);
  put16(sdir, 0x18, 0xFFFF);
  auto samp = std::vector<std::uint8_t>(256 + 0x28, 0);
  samp[256 + 8] = 0;
  samp[256 + 9] = 0x10;
  samp[256 + 0x18] = 0;
  samp[256 + 0x19] = 0x10;
  auto pool = std::vector<std::uint8_t>(80, 0);
  put32(pool, 0, 16);
  put32(pool, 4, 64);
  put32(pool, 8, 80);
  put32(pool, 12, 80);
  put32(pool, 16, 48);
  put16(pool, 20, 1);
  {
    const std::array<std::array<std::uint8_t, 8>, 5> cmds{{
        {0, 0, 1, 0x10, 0, 0, 0, 0},
        {0, 0, 1, 0x0C, 0, 0, 0, 0},
        {1, 15, 0, 0x1C, 0, 0xC8, 1, 0},
        {0, 0, 0, 0x04, 0xFF, 0xFF, 0, 0},
        {0, 0, 0, 0x00, 0, 0, 0, 0},
    }};
    for (std::size_t i = 0; i < cmds.size(); ++i) {
      for (std::size_t j = 0; j < 8; ++j) pool[24 + i * 8 + j] = cmds[i][j];
    }
  }
  put32(pool, 64, 16);
  put16(pool, 68, 1);
  const std::uint8_t adsr[8] = {12, 0, 232, 3, 0, 16, 20, 0};
  for (std::size_t i = 0; i < 8; ++i) pool[72 + i] = adsr[i];

  auto proj = std::vector<std::uint8_t>(0x160, 0);
  put32(proj, 0, 0x100);
  put16(proj, 4, 0);
  put16(proj, 6, 0);
  {
    const std::size_t sub = 8;
    put32(proj, 0x1C, 0x40);
    put32(proj, 0x20, 0x50);
    put32(proj, 0x24, 0x58);
    // program 0 -> direct macro 1
    put16(proj, sub + 0x40, 1);
    proj[sub + 0x45] = 0;
    proj[sub + 0x4D] = 0xFF;
    proj[sub + 0x55] = 0xFF;
    put16(proj, sub + 0x58, 0);  // song id
    for (std::size_t c = 0; c < 16; ++c) {
      const std::size_t e = sub + 0x5C + c * 8;
      proj[e] = 0;      // program
      proj[e + 1] = 127; // volume
      proj[e + 2] = 64;  // pan
    }
    put16(proj, sub + 0x58 + 0x84, 0xFFFF);
  }
  put32(proj, 0x100, 0x60);
  put16(proj, 0x104, 0);
  put16(proj, 0x106, 1);
  put32(proj, 0x108 + 20, 0x40);
  put16(proj, 0x108 + 0x40, 1);
  put16(proj, 0x108 + 0x44, 0x42);
  put16(proj, 0x108 + 0x46, 1);
  proj[0x108 + 0x4A] = 127;
  proj[0x108 + 0x4B] = 64;
  proj[0x108 + 0x4C] = 60;

  std::vector<std::uint8_t> rom(0x1000, 0);
  put32(rom, 0, 0x80371240u);
  putName(rom, 0x1E4, "data");
  const std::size_t base = 0x200;
  put32(rom, base, 0x100);
  put16(rom, base + 6, 32);
  const std::size_t manifest = 0x300;
  put32(rom, manifest, 0);
  put32(rom, manifest + 4, 0);
  put32(rom, manifest + 8, 0xFFFFFFFFu);
  rom[manifest + 12] = 0x80;
  put16(rom, manifest + 14, 6 * 32);
  putName(rom, manifest + 16, "sound");
  const char* names[] = {"test_SNG", "proj_SND", "pool_SND", "sdir_SND", "samp_SND"};
  const std::vector<std::uint8_t>* payloads[] = {&song, &proj, &pool, &sdir, &samp};
  std::size_t cursor = 0x400;
  for (int i = 0; i < 5; ++i) {
    const std::size_t e = manifest + (1 + i) * 32;
    put32(rom, e, static_cast<std::uint32_t>(cursor));
    put32(rom, e + 4, static_cast<std::uint32_t>(payloads[i]->size()));
    put32(rom, e + 8, 0xFFFFFFFFu);
    putName(rom, e + 16, names[i]);
    std::copy(payloads[i]->begin(), payloads[i]->end(), rom.begin() + base + cursor);
    cursor += (payloads[i]->size() + 3) & ~std::size_t(3);
  }
  return rom;
}

}  // namespace

int main() {
  // FIXTURE-FREE BASE: a synthetic cartridge carrying the MusyX asset envelope and one of each
  // sound file. This runs in CI and covers detection, the 6-byte _SNG event layout, the sample
  // decoder, the hub/score bridge, the VIBRATO fine-cents law and both catalogue tabs.
  {
    const auto synthetic = syntheticRom();
    check(akseq::codec::n64::looksLikeMusyxRom(synthetic),
          "synthetic: detects the MusyX asset envelope");
    auto cat = akseq::codec::n64::musyxRomCatalogue(synthetic);
    check(cat.ok(), "synthetic: catalogue builds");
    if (cat.ok()) {
      check(cat.value.music.size() == 1 && cat.value.music[0].title == "test",
            "synthetic: one named song row");
      check(cat.value.soundEffects.size() == 1 && cat.value.soundEffects[0].title.find("0x42") !=
                                                       std::string::npos,
            "synthetic: one SFX row");
    }
    akseq::driver::ImportOptions opt;
    opt.sourceSlot = 0;
    opt.sourceSlotKind = akseq::collection::SongKind::Music;
    akseq::codec::n64::MusyxEffects fx;
    auto song = akseq::codec::n64::importMusyxRom(synthetic, opt, &fx);
    check(song.ok(), "synthetic: song imports" +
                          (song.ok() ? std::string() : " (" + song.error.detail + ")"));
    if (song.ok()) {
      check(song.value.hubScore.tracks.size() == 1 &&
                song.value.hubScore.tracks[0].notes.size() == 2,
            "synthetic: two notes, one track (the 6-byte event records)");
      check(song.value.hubScore.tracks[0].notes.size() == 2 &&
                song.value.hubScore.tracks[0].notes[1].startTick == 192,
            "synthetic: second note is at tick 192");
      check(song.value.n64NativeBank != nullptr &&
                !song.value.n64NativeBank->samples.empty() &&
                song.value.n64NativeBank->samples[0].pcm.size() == 64,
            "synthetic: MusyX ADPCM decodes the declared frame count");
      check(fx.vibratoOps == 1 && !fx.lfos.empty() &&
                fx.lfos[0].rateHz > 4.99 && fx.lfos[0].rateHz < 5.01 &&
                fx.lfos[0].depthCentsPp > 29.99 && fx.lfos[0].depthCentsPp < 30.01,
            "synthetic: VIBRATO period 200 ms and 15 fine cents -> 5 Hz, 30 cents p-p");
      check(!song.value.hubScore.tracks[0].vibratos.empty() &&
                song.value.hubScore.tracks[0].vibratos.front().rateHz > 4.99,
            "synthetic: the vibrato reaches the central track lane");
      opt.sourceSlotKind = akseq::collection::SongKind::SoundEffect;
      auto sfx = akseq::codec::n64::importMusyxRom(synthetic, opt);
      check(sfx.ok() && sfx.value.hubScore.tracks.size() == 1 &&
                !sfx.value.hubScore.tracks[0].notes.empty(),
            "synthetic: direct SFX macro imports");
    }
    check(!akseq::codec::n64::decodeMusyxAdpcm(std::vector<std::uint8_t>(256, 0), 0,
                                               0).size(),
          "synthetic: zero declared frames decode to no PCM");
  }
  const char* env = std::getenv("AKSEQ_ROGUE_ROM");
  std::vector<std::uint8_t> rom = env != nullptr ? readFile(env) : readFile(
      "RogueSquadronN64/Star Wars - Rogue Squadron (USA) (Rev 1).z64");
  if (rom.empty()) {
    std::printf("n64_musyx: synthetic checks only (%d checks, %d failure(s)); set AKSEQ_ROGUE_ROM for the retail corpus\n",
                checks, failures);
    return failures == 0 ? 0 : 1;
  }
  check(akseq::codec::n64::looksLikeMusyxRom(rom), "detects the MusyX asset table");
  auto summary = akseq::codec::n64::summarizeMusyxRom(rom);
  check(summary.ok(), "summarizes the ROM");
  if (!summary.ok()) {
    std::printf("  %s\n", summary.error.detail.c_str());
    return 1;
  }
  std::printf("summary: %d songs, %d sfx, %d samples, %d macros, %d groups\n",
              summary.value.songCount, summary.value.sfxCount, summary.value.sampleCount,
              summary.value.macroCount, summary.value.groupCount);
  check(summary.value.songCount >= 95, "song catalogue has the cartridge's songs");
  check(summary.value.sfxCount == 128, "SFX table has 128 entries");
  check(summary.value.sampleCount >= 128, "sample directory decodes");
  auto cat = akseq::codec::n64::musyxRomCatalogue(rom);
  check(cat.ok(), "catalogue builds");
  if (cat.ok()) {
    check(cat.value.music.size() >= 95, "music rows present");
    check(cat.value.soundEffects.size() == 128, "SFX rows present");
    check(!cat.value.report.empty() && cat.value.report.front().find("RogueSquadron64Recomp") !=
                                           std::string::npos,
          "catalogue carries the recomp credit");
  }
  int firstMusic = -1;
  std::string firstName;
  if (cat.ok()) {
    for (std::size_t i = 0; i < cat.value.music.size(); ++i) {
      if (cat.value.music[i].title.find("c1l1_theme") != std::string::npos) {
        firstMusic = static_cast<int>(i);
        firstName = cat.value.music[i].title;
        break;
      }
    }
    if (firstMusic < 0 && !cat.value.music.empty()) firstMusic = 0;
  }
  if (firstMusic >= 0) {
    akseq::driver::ImportOptions opt;
    opt.sourceSlot = firstMusic;
    opt.sourceSlotKind = akseq::collection::SongKind::Music;
    akseq::codec::n64::MusyxEffects fx;
    auto song = akseq::codec::n64::importMusyxRom(rom, opt, &fx);
    check(song.ok(), "music row imports: " + firstName);
    if (song.ok()) {
      const auto& s = song.value;
      check(!s.sequence.tracks.empty(), "music has tracks");
      check(!s.hubScore.tracks.empty(), "hub score has tracks");
      check(s.hubProjectionProvided, "hub is driver-supplied");
      check(s.n64NativeBank != nullptr && !s.n64NativeBank->samples.empty(),
            "native PCM bank present");
      check(s.sourceDriverId == "n64musyx", "source id is n64musyx");
      std::size_t notes = 0, withSamples = 0;
      for (const auto& t : s.hubScore.tracks) notes += t.notes.size();
      for (const auto& t : s.sequence.tracks) {
        for (const auto& e : t.events) {
          if (e.category == akseq::codec::akao::Category::Note) ++withSamples;
        }
      }
      std::printf("import %s: %zu hub tracks, %zu hub notes, %zu sequence notes, %zu instruments\n",
                  firstName.c_str(), s.hubScore.tracks.size(), notes, withSamples,
                  s.bank.articulations.size());
      check(notes > 0, "music resolves at least one note");
      check(withSamples > 0, "canonical display notes exist");
      check(s.n64NativeBank->samples.size() == s.bank.articulations.size(),
            "native rows parallel the canonical bank rows");
      std::size_t nonzeroPcm = 0;
      std::size_t totalPcm = 0;
      for (const auto& ns : s.n64NativeBank->samples) {
        totalPcm += ns.pcm.size();
        for (const auto v : ns.pcm) nonzeroPcm += v != 0 ? 1 : 0;
      }
      std::printf("pcm: %zu/%zu non-zero samples; first native row %zu frames, env=%d a=%.3f d=%.3f s=%.3f r=%.3f\n",
                  nonzeroPcm, totalPcm,
                  s.n64NativeBank->samples.empty() ? 0 : s.n64NativeBank->samples[0].pcm.size(),
                  s.n64NativeBank->samples.empty() ? 0 : int(s.n64NativeBank->samples[0].hasNativeEnvelope),
                  s.n64NativeBank->samples.empty() ? 0 : s.n64NativeBank->samples[0].attackSeconds,
                  s.n64NativeBank->samples.empty() ? 0 : s.n64NativeBank->samples[0].decaySeconds,
                  s.n64NativeBank->samples.empty() ? 0 : s.n64NativeBank->samples[0].sustainLevel,
                  s.n64NativeBank->samples.empty() ? 0 : s.n64NativeBank->samples[0].releaseSeconds);
      check(nonzeroPcm > totalPcm / 2, "decoded MusyX PCM is non-silent");
      check(!fx.lfos.empty() || !fx.notes.empty(), "effect report is populated");
      std::printf("effects: %zu lfo records, vibrato=%d ramps=%d ctl-sine=%d mod=%d bend=%d\n",
                  fx.lfos.size(), fx.vibratoOps, fx.pitchRampOps, fx.controllerSineOps,
                  fx.modWheelEvents, fx.bendEvents);
      // The imported hub is the score the N64 renderer receives. Configure the same engine the app
      // builds, sound one second, and verify the native sample chain resolved and produced audio.
      auto schedule = akseq::play::scheduleFromHub(s.hubScore);
      std::string scheduleError;
      const bool scheduleOk = akseq::play::validateHubSchedule(schedule, &scheduleError);
      check(scheduleOk, "MusyX hub schedule validates: " + scheduleError);
      akseq::play::N64RendererConfig config;
      config.sampleRate = 44100;
      config.maxVoices = 32;
      config.material = s.n64NativeBank;
      config.reverbSystem = akseq::play::N64ReverbSystem::MusyX;
      if (s.musyxFx != nullptr) {
        akseq::play::N64ReverbParameters rp;
        rp.system = akseq::play::N64ReverbSystem::MusyX;
        rp.musyxLengthMs = s.musyxFx->reverb.lengthMs;
        rp.musyxDelayMs = s.musyxFx->reverb.delayMs;
        rp.musyxTapGainQ15 = s.musyxFx->reverb.tapGainQ15;
        rp.musyxFirGainQ15 = s.musyxFx->reverb.firGainQ15;
        rp.musyxFir = s.musyxFx->reverb.fir;
        config.customReverbParameters = rp;
      }
      akseq::play::N64Renderer renderer(config);
      std::string err;
      const bool configured = renderer.configureFromPlan(schedule, &err);
      check(configured, "N64 renderer configures from the MusyX hub plan: " + err);
      check(renderer.plannedNotes() > 0 && renderer.plannedNotesWithSample() > 0,
            "N64 renderer resolves MusyX hub notes to native decoded samples");
      check(renderer.plannedNotesWithSample() == renderer.plannedNotes(),
            "every planned MusyX note has a native sample");
      // c1l1_theme's first 16 s is its ambient lead-in (first note at tick 12230, 768 ticks/s).
      std::vector<float> left(44100 * 20), right(44100 * 20);
      for (const auto& t : schedule.tracks) {
        if (!t.notes.empty()) {
          std::printf("first scheduled note: track %d tick %d dur %d pitch %.1f vel %.3f inst '%s' program %d\n",
                      t.id, t.notes.front().startTick, t.notes.front().durationTicks,
                      t.notes.front().pitch, t.notes.front().velocity, t.notes.front().instrumentId.c_str(),
                      t.notes.front().program);
          break;
        }
      }
      for (const auto& line : renderer.report()) {
        if (line.rfind("engine:", 0) == 0 || line.rfind("reverb", 0) == 0 ||
            line.rfind("pitch", 0) == 0) {
          std::printf("  rpt: %s\n", line.c_str());
        }
      }
      renderer.render(left.data(), right.data(), left.size());
      float peak = 0.0f;
      double sumsq = 0.0;
      for (std::size_t i = 0; i < left.size(); ++i) {
        peak = std::max(peak, std::max(std::abs(left[i]), std::abs(right[i])));
        sumsq += static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i];
      }
      const double rms = std::sqrt(sumsq / static_cast<double>(left.size() * 2));
      std::printf("render: peak=%.4f rms=%.5f planned=%zu withSample=%zu\n", peak, rms,
                  renderer.plannedNotes(), renderer.plannedNotesWithSample());
      check(peak > 0.001f && rms > 0.0001, "the native renderer produces audible PCM for the MusyX song");
    }
  }
  if (cat.ok() && !cat.value.soundEffects.empty()) {
    akseq::driver::ImportOptions opt;
    opt.sourceSlot = 0;
    opt.sourceSlotKind = akseq::collection::SongKind::SoundEffect;
    akseq::codec::n64::MusyxEffects fx;
    auto song = akseq::codec::n64::importMusyxRom(rom, opt, &fx);
    check(song.ok(), "first SFX imports");
    if (song.ok()) {
      check(!song.value.hubScore.tracks.empty(), "SFX has a hub track");
      check(song.value.n64NativeBank != nullptr && !song.value.n64NativeBank->samples.empty(),
            "SFX has native PCM");
      std::printf("sfx: %s, %zu instrument(s), %zu sample(s)\n",
                  song.value.songName.c_str(), song.value.bank.articulations.size(),
                  song.value.n64NativeBank->samples.size());
    }
  }
  std::printf("n64_musyx: %d checks, %d failure(s)\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
