// Akao Sequencer — Factor 5 MusyX (Rogue Squadron N64) input driver checks.
//
// The synthetic container test runs without game data. The retail-ROM half is fixture-gated through
// AKSEQ_ROGUE_ROM and is the only place the full 97-song / 128-SFX / 165-sample corpus is measured.
#include "akseq/codec/n64/musyx.h"
#include "akseq/driver/driver.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/n64_renderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

void writeWavStereo16(const char* path, const std::vector<float>& left,
                      const std::vector<float>& right, unsigned rate) {
  std::ofstream f(path, std::ios::binary);
  if (!f) return;
  const std::uint32_t dataBytes = static_cast<std::uint32_t>(left.size() * 4);
  std::uint8_t h[44] = {};
  auto put32 = [&](int o, std::uint32_t v) {
    h[o] = v & 255; h[o + 1] = (v >> 8) & 255; h[o + 2] = (v >> 16) & 255; h[o + 3] = (v >> 24) & 255;
  };
  auto put16 = [&](int o, std::uint32_t v) {
    h[o] = v & 255; h[o + 1] = (v >> 8) & 255;
  };
  h[0] = 'R'; h[1] = 'I'; h[2] = 'F'; h[3] = 'F';
  put32(4, 36 + dataBytes); h[8] = 'W'; h[9] = 'A'; h[10] = 'V'; h[11] = 'E';
  h[12] = 'f'; h[13] = 'm'; h[14] = 't'; h[15] = ' ';
  put32(16, 16); put16(20, 1); put16(22, 2); put32(24, rate);
  put32(28, rate * 4); put16(32, 4); put16(34, 16);
  h[36] = 'd'; h[37] = 'a'; h[38] = 't'; h[39] = 'a'; put32(40, dataBytes);
  f.write(reinterpret_cast<const char*>(h), 44);
  for (std::size_t i = 0; i < left.size(); ++i) {
    auto s16 = [](float v) -> std::int16_t {
      v = std::clamp(v, -1.0f, 1.0f);
      return static_cast<std::int16_t>(std::lrint(v * 32767.0f));
    };
    const std::int16_t l = s16(left[i]), r = s16(right[i]);
    f.write(reinterpret_cast<const char*>(&l), 2);
    f.write(reinterpret_cast<const char*>(&r), 2);
  }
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
    const std::size_t e = 0x160 + 0x0C;
    put16(song, e, 0); song[e + 2] = 60; song[e + 3] = 100; put16(song, e + 4, 192);
    put16(song, e + 6, 192); song[e + 8] = 62; song[e + 9] = 100; put16(song, e + 10, 192);
    put16(song, e + 12, 0); song[e + 14] = 0xFF; song[e + 15] = 0xFF;
  }
  auto sdir = std::vector<std::uint8_t>(0x30, 0);
  put16(sdir, 0, 1);
  put32(sdir, 4, 0);
  sdir[8] = 60;
  put16(sdir, 10, 22050);
  put32(sdir, 12, 64);
  put32(sdir, 16, 0);       // loop 64 frames: the VM's second StartSample/envelope lasts
  put32(sdir, 20, 64);
  put16(sdir, 0x18, 0xFFFF);
  auto samp = std::vector<std::uint8_t>(256 + 0x28, 0);
  samp[256 + 8] = 0;
  samp[256 + 9] = 0x10;
  samp[256 + 0x18] = 0;
  samp[256 + 0x19] = 0x10;
  auto pool = std::vector<std::uint8_t>(128, 0);
  put32(pool, 0, 16);
  put32(pool, 4, 112);
  put32(pool, 8, 128);
  put32(pool, 12, 128);
  put32(pool, 16, 96);
  put16(pool, 20, 1);
  {
    const std::array<std::array<std::uint8_t, 8>, 11> cmds{{
        {1, 50, 2, 0x18, 0, 0, 0, 0},  // ADDNOTE: +2 semitones, +50 cents, original key
        {0, 0, 1, 0x10, 0, 0, 0, 0},
        {0, 0, 1, 0x0C, 0, 0, 0, 0},
        {1, 15, 0, 0x1C, 0, 0xC8, 1, 0},
        {0, 0, 0, 0x07, 0x00, 0x14, 0x01, 0x00},  // wait 20 ms
        {25, 0, 0, 0x0F, 0x00, 0x64, 0x01, 0x00}, // $0F volume ramp to zero over 100 ms
        {0, 0, 0, 0x07, 0x00, 0x32, 0x01, 0x00},  // wait 50 ms
        {0, 0, 1, 0x10, 0, 0, 0, 0},              // second StartSample of the same voice
        {0, 0, 0, 0x07, 0x00, 0x1E, 0x01, 0x00},  // wait 30 ms
        {0, 0, 0, 0x11, 0, 0, 0, 0},              // $11 release
        {0, 0, 0, 0x00, 0, 0, 0, 0},
    }};
    for (std::size_t i = 0; i < cmds.size(); ++i) {
      for (std::size_t j = 0; j < 8; ++j) pool[24 + i * 8 + j] = cmds[i][j];
    }
  }
  put32(pool, 112, 16);
  put16(pool, 116, 1);
  const std::uint8_t adsr[8] = {12, 0, 232, 3, 0, 16, 20, 0};
  for (std::size_t i = 0; i < 8; ++i) pool[120 + i] = adsr[i];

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
      const auto& synthNotes = song.value.hubScore.tracks.empty()
                                   ? std::vector<akseq::hub::HubNote>{}
                                   : song.value.hubScore.tracks[0].notes;
      check(song.value.hubScore.tracks.size() == 1 && synthNotes.size() == 4,
            "synthetic: VM flattens the two StartSample calls for each of two notes");
      check(synthNotes.size() == 4 && synthNotes[0].startTick == 0 &&
                synthNotes[1].startTick > 0 && synthNotes[1].startTick < 192 &&
                synthNotes[2].startTick == 192 && synthNotes[3].startTick > 192,
            "synthetic: second StartSample becomes its own later hub note segment");
      check(!synthNotes.empty() && std::abs(synthNotes[0].pitch - 62.5) < 1e-6,
            "synthetic: $18 ADDNOTE +2 semitones / +50 cents reaches the hub pitch");
      bool rampVariant = false;
      bool energyMatchedRelease = false;
      if (song.value.n64NativeBank != nullptr) {
        for (const auto& native : song.value.n64NativeBank->samples) {
          if (native.hasNativeEnvelope && native.releaseSeconds > 0.05 &&
              native.sustainLevel > 0.9) {
            rampVariant = true;
          }
          if (native.hasNativeEnvelope && native.releaseSeconds > 0.035 &&
              native.releaseSeconds < 0.08 && native.sustainLevel > 0.9) {
            energyMatchedRelease = true;
          }
        }
      }
      check(rampVariant,
            "synthetic: $0F fade keeps a held level and becomes a native release tail");
      check(energyMatchedRelease,
            "synthetic: $0F 100 ms ramp uses energy-matched release (~0.056 s, not full 0.10 s)");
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
      const auto lanes = akseq::edit::hubEffectLanes(song.value.hubScore.tracks[0]);
      bool rackHasVibrato = false;
      for (const auto& lane : lanes) {
        rackHasVibrato = rackHasVibrato ||
                         (lane.kind == akseq::edit::EffectKind::VibratoDepth &&
                          !lane.points.empty());
      }
      check(rackHasVibrato, "synthetic: the hub-driven Effects Rack has a Vibrato lane");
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
  // Synthetic check for STARTSAMPLE offsets (b0=0 fixed, b0=1 velocity-scaled) and SCALEVOLUME vol2.
  {
    auto rom2 = syntheticRom();
    // Locate pool_SND and sdir_SND/samp_SND inside syntheticRom() (base = 0x200, cursor starts at 0x400).
    // manifest entries: 0=dir, 1=test_SNG, 2=proj_SND, 3=pool_SND, 4=sdir_SND, 5=samp_SND
    const std::size_t base = 0x200;
    const std::size_t manifest = 0x300;
    auto entryOffset = [&](int idx) -> std::size_t {
      const std::size_t e = manifest + static_cast<std::size_t>(idx) * 32;
      return base + ((std::uint32_t(rom2[e]) << 24) | (std::uint32_t(rom2[e + 1]) << 16) |
                     (std::uint32_t(rom2[e + 2]) << 8) | rom2[e + 3]);
    };
    const std::size_t poolOff = entryOffset(3);
    const std::size_t sdirOff = entryOffset(4);
    const std::size_t sampOff = entryOffset(5);
    // Grow samp_SND to hold 1024 frames (256-byte book + 16 * 0x28 bytes) and update sdir/manifest.
    const std::uint32_t frames = 1024;
    const std::uint32_t newSampSize = 256 + 16 * 0x28;
    const std::uint32_t oldSampOff = static_cast<std::uint32_t>(sampOff - base);
    if (rom2.size() < sampOff + newSampSize) rom2.resize(sampOff + newSampSize, 0);
    // Manifest entry 5 size
    put32(rom2, manifest + 5 * 32 + 4, newSampSize);
    (void)oldSampOff;
    // Update sdir entry 0: non-looped, 1024 frames
    put32(rom2, sdirOff + 12, frames);
    put32(rom2, sdirOff + 16, 0);
    put32(rom2, sdirOff + 20, 0);
    // Rewrite macro 1 commands:
    //   0: SCALEVOLUME vol = 32 (b2=0, b1=32)
    //   1: SCALEVOLUME vol = vol2 * 127/127 (b2=127, b1=0, vol2 flag = 1) -> restores 100
    //   2: STARTSAMPLE smp 1, b0=0, off=100 (fixed -> 1024 - 100 = 924 frames)
    //   3: WAIT 20 ms
    //   4: STARTSAMPLE smp 1, b0=1, off=1024 (at vol=100: 27*1024/127=217 -> bucket 256 -> 768 frames)
    //   5: WAIT 20 ms
    //   6: END
    const std::array<std::array<std::uint8_t, 8>, 11> cmds{{
        {0, 32, 0, 0x0D, 0, 0, 0, 0},
        {0, 0, 127, 0x0D, 0, 0, 1, 0},
        {0, 0, 1, 0x10, 0, 0, 0, 100},
        {0, 0, 0, 0x07, 0, 20, 1, 0},
        {1, 0, 1, 0x10, 0, 0, 0x04, 0x00},
        {0, 0, 0, 0x07, 0, 20, 1, 0},
        {0, 0, 0, 0x00, 0, 0, 0, 0},
        {0, 0, 0, 0x00, 0, 0, 0, 0},
        {0, 0, 0, 0x00, 0, 0, 0, 0},
        {0, 0, 0, 0x00, 0, 0, 0, 0},
        {0, 0, 0, 0x00, 0, 0, 0, 0},
    }};
    for (std::size_t i = 0; i < cmds.size(); ++i) {
      for (std::size_t j = 0; j < 8; ++j) rom2[poolOff + 24 + i * 8 + j] = cmds[i][j];
    }
    akseq::driver::ImportOptions opt;
    opt.sourceSlot = 0;
    opt.sourceSlotKind = akseq::collection::SongKind::Music;
    auto res = akseq::codec::n64::importMusyxRom(rom2, opt);
    check(res.ok(), "synthetic offsets/vol2: imports");
    if (res.ok() && res.value.n64NativeBank != nullptr && !res.value.hubScore.tracks.empty()) {
      const auto& t = res.value.hubScore.tracks[0];
      check(t.notes.size() == 4, "synthetic offsets/vol2: 4 segments");
      // First note starts with vel=100 restored via vol2 flag -> velocity = (100/127)^1.1 ≈ 0.768
      const double expectedVel = std::pow(100.0 / 127.0, 1.1);
      check(!t.notes.empty() && std::abs(t.notes[0].velocity - expectedVel) < 0.02,
            "synthetic offsets/vol2: SCALEVOLUME vol2 restores incoming velocity");
      bool sawFixedSlice = false;
      bool sawVarSlice = false;
      for (const auto& ns : res.value.n64NativeBank->samples) {
        if (ns.pcm.size() == 924) sawFixedSlice = true;
        if (ns.pcm.size() == 768) sawVarSlice = true;
      }
      check(sawFixedSlice, "synthetic offsets/vol2: STARTSAMPLE b0=0 slices exact offset (1024-100=924)");
      check(sawVarSlice, "synthetic offsets/vol2: STARTSAMPLE b0=1 slices bucketed offset (1024-256=768)");
    }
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
  // OPTIONAL WAV DUMP for oracle work: AKSEQ_MUSYX_WAV=<file> renders the selected row through
  // the same N64Renderer the app builds. AKSEQ_MUSYX_TITLE defaults to logo1 (the YouTube
  // soundtrack's "Logos" track).
  if (cat.ok()) {
    const char* wav = std::getenv("AKSEQ_MUSYX_WAV");
    if (wav != nullptr && wav[0] != 0) {
      const char* titleEnv = std::getenv("AKSEQ_MUSYX_TITLE");
      const std::string wanted = titleEnv != nullptr ? titleEnv : "logo1";
      int row = -1;
      for (std::size_t i = 0; i < cat.value.music.size(); ++i) {
        if (cat.value.music[i].title == wanted) {
          row = static_cast<int>(i);
          break;
        }
      }
      if (row >= 0) {
        akseq::driver::ImportOptions opt;
        opt.sourceSlot = row;
        opt.sourceSlotKind = akseq::collection::SongKind::Music;
        akseq::codec::n64::MusyxEffects fx;
        auto s = akseq::codec::n64::importMusyxRom(rom, opt, &fx);
        if (s.ok()) {
          if (const char* solo = std::getenv("AKSEQ_MUSYX_SOLO")) {
            const int wanted = std::atoi(solo);
            auto& tracks = s.value.hubScore.tracks;
            tracks.erase(std::remove_if(tracks.begin(), tracks.end(),
                                        [wanted](const akseq::hub::HubTrack& t) { return t.id != wanted; }),
                         tracks.end());
          }
          if (std::getenv("AKSEQ_MUSYX_DEBUG_ALL") != nullptr) {
            for (const auto& t : s.value.hubScore.tracks) {
              for (std::size_t ni = 0; ni < t.notes.size(); ++ni) {
                const auto& n = t.notes[ni];
                const char* instrument = ni < t.programs.size()
                                             ? t.programs[ni].instrumentId.c_str()
                                             : "";
                std::printf("vmall %d %d %d %.4f %.6f %s\n", t.id, n.startTick,
                            n.durationTicks, n.pitch, n.velocity, instrument);
              }
            }
          }
          if (std::getenv("AKSEQ_MUSYX_DEBUG_VM") != nullptr) {
            const int wantedTrack = std::getenv("AKSEQ_MUSYX_DEBUG_TRACK") != nullptr
                                        ? std::atoi(std::getenv("AKSEQ_MUSYX_DEBUG_TRACK"))
                                        : 13;
            for (const auto& t : s.value.hubScore.tracks) {
              if (t.id != wantedTrack) continue;
              std::size_t shown = 0;
              for (std::size_t ni = 0; ni < t.notes.size(); ++ni) {
                const auto& n = t.notes[ni];
                if (shown++ >= 12) break;
                const char* instrument = ni < t.programs.size()
                                             ? t.programs[ni].instrumentId.c_str()
                                             : "";
                std::printf("vmseg track=%d tick=%d dur=%d pitch=%.2f vel=%.4f instr=%s\n",
                            t.id, n.startTick, n.durationTicks, n.pitch, n.velocity, instrument);
                if (const char* envText = std::strstr(instrument, ":env:")) {
                  const int envIndex = std::atoi(envText + 5);
                  if (envIndex >= 0 &&
                      static_cast<std::size_t>(envIndex) < s.value.n64NativeBank->samples.size()) {
                    const auto& native = s.value.n64NativeBank->samples[envIndex];
                    std::printf("  env[%d] a=%.4f d=%.4f s=%.4f r=%.4f\n", envIndex,
                                native.attackSeconds, native.decaySeconds, native.sustainLevel,
                                native.releaseSeconds);
                  }
                }
              }
            }
            for (const auto& line : s.value.report) {
              if (line.find("SoundMacro VM") != std::string::npos) std::printf("%s\n", line.c_str());
            }
          }
          akseq::play::N64RendererConfig config;
          config.sampleRate = 44100;
          config.maxVoices = 32;
          config.material = s.value.n64NativeBank;
          config.reverbSystem = akseq::play::N64ReverbSystem::MusyX;
          akseq::play::N64ReverbParameters rp;
          rp.system = akseq::play::N64ReverbSystem::MusyX;
          rp.nativeSampleRate = 22050;
          if (fx.reverb.present) {
            rp.musyxLengthMs = fx.reverb.lengthMs;
            rp.musyxDelayMs = fx.reverb.delayMs;
            rp.musyxTapGainQ15 = fx.reverb.tapGainQ15;
            rp.musyxFirGainQ15 = fx.reverb.firGainQ15;
            rp.musyxFir = fx.reverb.fir;
          }
          config.customReverbParameters = rp;
          akseq::play::N64Renderer renderer(config);
          auto schedule = akseq::play::scheduleFromHub(s.value.hubScore);
          std::string err;
          if (renderer.configureFromPlan(schedule, &err)) {
            const std::size_t frames = 36u * 44100u;
            std::vector<float> left(frames), right(frames);
            renderer.render(left.data(), right.data(), frames);
            writeWavStereo16(wav, left, right, 44100);
            double ss = 0.0;
            float peak = 0.0f;
            for (std::size_t i = 0; i < frames; ++i) {
              peak = std::max(peak, std::max(std::abs(left[i]), std::abs(right[i])));
              ss += double(left[i]) * left[i] + double(right[i]) * right[i];
            }
            std::printf("wav: %s <- %s, peak %.4f rms %.5f planned %zu\n", wav,
                        s.value.songName.c_str(), peak, std::sqrt(ss / (frames * 2)),
                        renderer.plannedNotes());
          } else {
            std::printf("wav: renderer refused: %s\n", err.c_str());
          }
        }
      }
    }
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
      std::size_t hubVibratos = 0, hubReverbControls = 0;
      for (const auto& t : s.hubScore.tracks) {
        hubVibratos += t.vibratos.size();
        for (const auto& c : t.controls) {
          hubReverbControls += c.param == akseq::hub::HubLevelParam::ReverbSend ? 1 : 0;
        }
      }
      std::printf("hub lanes: %zu vibrato point(s), %zu reverb-send control(s)\n",
                  hubVibratos, hubReverbControls);
      for (std::size_t ti = 0; ti < s.hubScore.tracks.size(); ++ti) {
        if (!s.hubScore.tracks[ti].vibratos.empty()) {
          std::printf("  vibrato on hub track id %d (row %zu): %zu point(s)\n",
                      s.hubScore.tracks[ti].id, ti,
                      s.hubScore.tracks[ti].vibratos.size());
        }
      }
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
      for (std::size_t i = 0; i < fx.lfos.size() && i < 4; ++i) {
        std::printf("  lfo[%zu]: %s macro=%d rate=%.6f Hz depth=%.2f cents-pp\n", i,
                    akseq::codec::n64::musyxLfoKindName(fx.lfos[i].kind), fx.lfos[i].macroId,
                    fx.lfos[i].rateHz, fx.lfos[i].depthCentsPp);
      }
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
  if (cat.ok()) {
    int logo = -1;
    for (std::size_t i = 0; i < cat.value.music.size(); ++i) {
      if (cat.value.music[i].title == "logo1") { logo = static_cast<int>(i); break; }
    }
    if (logo >= 0) {
      akseq::driver::ImportOptions opt;
      opt.sourceSlot = logo;
      opt.sourceSlotKind = akseq::collection::SongKind::Music;
      akseq::codec::n64::MusyxEffects fx;
      const auto t0 = std::chrono::steady_clock::now();
      auto song = akseq::codec::n64::importMusyxRom(rom, opt, &fx);
      const auto t1 = std::chrono::steady_clock::now();
      auto songRepeat = akseq::codec::n64::importMusyxRom(rom, opt);
      const auto t2 = std::chrono::steady_clock::now();
      const double firstMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
      const double repeatMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
      std::printf("logo1 timing: import=%.1f ms, repeat=%.1f ms, arts=%zu\n",
                  firstMs, repeatMs, song.ok() ? song.value.bank.articulations.size() : 0);
      check(song.ok(), "logo1 imports");
      if (song.ok()) {
        std::size_t total = 0;
        for (const auto& t : song.value.hubScore.tracks) total += t.notes.size();
        check(total == 778, "logo1 VM flattens 534 voices to 778 sample segments");
        check(fx.unresolvedOps == 0, "every SoundMacro opcode used by logo1 is executed");
        bool vmNote = false;
        for (const auto& line : fx.notes) vmNote = vmNote || line.find("SoundMacro VM:") != std::string::npos;
        check(vmNote, "the import reports its SoundMacro VM execution counts");
        for (const auto& t : song.value.hubScore.tracks) {
          if (t.id != 13) continue;
          check(t.notes.size() >= 2 && t.notes[0].startTick == 96 &&
                    t.notes[0].durationTicks == 120 &&
                    std::abs(t.notes[0].pitch - 54.98) < 0.001,
                "logo1 track 13 opens with the 77 sample attack (tick 96, 120 ticks)");
          std::size_t sustain = t.notes.size();
          for (std::size_t ni = 0; ni < t.notes.size(); ++ni) {
            if (t.notes[ni].startTick == 216) { sustain = ni; break; }
          }
          check(sustain < t.notes.size() && t.notes[sustain].durationTicks == 75 &&
                    std::abs(t.notes[sustain].pitch - 54.98) < 0.001,
                "logo1 track 13 switches to its 34 sample at tick216 and holds only 75 ticks");
          check(sustain < t.programs.size() &&
                    t.programs[0].instrumentId.find(":smp:77:") != std::string::npos &&
                    t.programs[sustain].instrumentId.find(":smp:34:") != std::string::npos,
                "logo1 track 13 segments carry distinct sample-77/34 instrument variants");
          if (sustain < t.programs.size()) {
            const auto at = t.programs[sustain].instrumentId.rfind(":env:");
            const int envIndex = at == std::string::npos
                                     ? -1
                                     : std::atoi(t.programs[sustain].instrumentId.c_str() + at + 5);
            const auto* native = envIndex >= 0
                                     ? &song.value.n64NativeBank->samples[static_cast<std::size_t>(envIndex)]
                                     : nullptr;
            check(native != nullptr && native->releaseSeconds > 0.65 &&
                      native->releaseSeconds < 1.05 &&
                      std::abs(native->attackSeconds - 0.0871) < 0.002 &&
                      native->sustainLevel > 0.99,
                  "logo1 sample34 holds at full level then uses energy-matched release (~0.80 s)");
          }
        }
      }
    }
  }
  if (cat.ok()) {
    int roguetheme = -1;
    for (std::size_t i = 0; i < cat.value.music.size(); ++i) {
      if (cat.value.music[i].title == "roguetheme") {
        roguetheme = static_cast<int>(i);
        break;
      }
    }
    if (roguetheme >= 0) {
      akseq::driver::ImportOptions opt;
      opt.sourceSlot = roguetheme;
      opt.sourceSlotKind = akseq::collection::SongKind::Music;
      akseq::codec::n64::MusyxEffects fx;
      auto song = akseq::codec::n64::importMusyxRom(rom, opt, &fx);
      check(song.ok(), "roguetheme imports");
      if (song.ok()) {
        check(fx.reverb.present && fx.reverb.delayMs == 155 &&
                  fx.reverb.tapGainQ15 == 0x7800 && fx.reverb.firGainQ15 == 0x4100,
              "roguetheme carries the measured menu A/B REE preset");
        akseq::play::N64RendererConfig config;
        config.sampleRate = 22050;
        config.material = song.value.n64NativeBank;
        config.reverbSystem = akseq::play::N64ReverbSystem::MusyX;
        akseq::play::N64ReverbParameters rp;
        rp.system = akseq::play::N64ReverbSystem::MusyX;
        rp.nativeSampleRate = 22050;
        rp.musyxLengthMs = fx.reverb.lengthMs;
        rp.musyxDelayMs = fx.reverb.delayMs;
        rp.musyxTapGainQ15 = fx.reverb.tapGainQ15;
        rp.musyxFirGainQ15 = fx.reverb.firGainQ15;
        rp.musyxFir = fx.reverb.fir;
        config.customReverbParameters = rp;
        akseq::play::N64Renderer renderer(config);
        std::string err;
        const auto schedule = akseq::play::scheduleFromHub(song.value.hubScore);
        const bool configured = renderer.configureFromPlan(schedule, &err);
        bool reverbReport = false;
        for (const auto& line : renderer.report()) {
          reverbReport = reverbReport ||
                         line.find("Factor 5 MusyX REE, 155 ms tap") != std::string::npos;
        }
        check(configured && reverbReport,
              "the N64 renderer configures the MusyX REE for roguetheme" +
                  (configured ? std::string() : " (" + err + ")"));
        std::vector<float> left(22050), right(22050);
        renderer.render(left.data(), right.data(), left.size());
        bool audible = false;
        for (std::size_t i = 0; i < left.size(); ++i) {
          audible = audible || std::abs(left[i]) > 1e-4f || std::abs(right[i]) > 1e-4f;
        }
        check(audible, "roguetheme sounds through the N64 renderer with its MusyX REE");
      }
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
