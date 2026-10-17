// BUG #3: A SONG'S CHANNELS ARE 16-BIT OFFSETS FROM THE TRACK REGION, AND EVERY ONE MUST DECODE.
//
// The user: "The Battle Theme ONLY has two tracks displaying, the two string tracks."
//
// `105 Battle Theme`'s header lists `FE69 0075 023F 0419 FF76 019F 0319 03CE`. The decoder turned each into
// `window + pointer`, which for the six BELOW the region's own address (0xFE69) resolved to 0x080075..
// 0x0803CE -- the driver's area -- and every one was rejected as out of range, so the song decoded as TWO
// tracks. The cartridge plays eight (Mesen, `105 Battle Theme.spc`: all eight voices sounding, with the
// programs the song's own channels carry, 32..37).
//
// THE RULE IS DOCUMENTED, not inferred: docs/49 section 3 gives the V4 header from VGMTrans' `parseHeader`
// with the predicate `every track pointer t: t == E (NULL) or (t - D) mod 0x10000 < span`, where D is the
// TRACK REGION address. So a channel is `region + ((t - D) mod 0x10000)` -- algebraically IDENTICAL to
// `window + t` for every pointer at or above D, which is why 75 songs worked, and different only below D,
// which is the six this song was losing.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

}  // namespace

int main() {
  std::printf("ff6_channel_pointers: every channel a song declares must decode\n");
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  const char* env = std::getenv("AKSEQ_FF6_ROM");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
  // AUDIT 04 T-14: use the fixture directory CMake defines, not the process CWD. The relative fallback made
  // this test depend on WORKING_DIRECTORY being the source tree; a read-only checkout or any other CWD skipped it.
  #ifdef AKSEQ_FF6_DIR
  const std::string path = env != nullptr ? env : AKSEQ_FF6_DIR "/Final Fantasy VI (Japan).sfc";
  #else
  const std::string path = env != nullptr ? env : "FF6SNES/Final Fantasy VI (Japan).sfc";
  #endif
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::printf("SKIP: no ROM at %s\n", path.c_str());
    return 3;
  }
  const std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(in)), {});

  // ---- THE SONG THE USER REPORTED ------------------------------------------------------------------
  const auto battle = akseq::codec::snes::decodeFf6RomSong(rom, akseq::codec::snes::kFf6RomSongs[33]);
  check(battle.ok(), "105 Battle Theme decodes");
  if (battle.ok()) {
    int sounding = 0;
    int looping = 0;
    std::int32_t firstLoopTick = -1;
    bool loopTicksAgree = true;
    for (const auto& track : battle.value.tracks) {
      if (track.events.empty()) continue;
      ++sounding;
      if (track.end == akseq::codec::snes::Ff6TrackEnd::GotoLoop) {
        ++looping;
        if (firstLoopTick < 0) firstLoopTick = track.loopTick;
        else if (track.loopTick != firstLoopTick) loopTicksAgree = false;
      }
    }
    std::printf("    Battle Theme: %d of %zu track(s) carry events, %d loop\n", sounding,
                battle.value.tracks.size(), looping);
    // TWO was the defect (tracks 0 and 4); the cartridge plays all eight.
    check(sounding == 8, "ALL EIGHT channels carry events (the defect decoded exactly two)");
    check(looping == 8, "and all eight are looping channels, as the cartridge's per-channel $F6 makes them");
    check(loopTicksAgree, "with the same loop tick on every channel, which is what makes them stay in step");
  }

  // ---- AND THE SONGS THAT ALREADY WORKED MUST KEEP WORKING -----------------------------------------
  //
  // `303 The Fierce Battle` and `118 Gau` are the fixtures the loop work used; both decoded 8 of 8 before
  // this change, and the documented rule is algebraically the old one for pointers at or above D, so they
  // must be untouched.
  for (const std::size_t song : {5u, 44u, 11u, 16u}) {
    const auto decoded = akseq::codec::snes::decodeFf6RomSong(rom, akseq::codec::snes::kFf6RomSongs[song]);
    if (!decoded.ok()) {
      check(false, std::string("song ") + std::to_string(song) + " decodes");
      continue;
    }
    int sounding = 0;
    for (const auto& track : decoded.value.tracks) {
      if (!track.events.empty()) ++sounding;
    }
    std::printf("    song %zu '%s': %d of %zu track(s) carry events\n", song,
                akseq::codec::snes::kFf6RomSongs[song].title, sounding, decoded.value.tracks.size());
    check(sounding == 8, std::string("song ") + std::to_string(song) +
                             " still decodes all eight channels (118 Gau, 303 The Fierce Battle, 219 Relm, "
                             "124 The Decisive Battle)");
  }

  // ---- THE WHOLE CORPUS: NO SONG MAY DECODE TO NOTHING ----------------------------------------------
  int songsChecked = 0;
  int songsWithNoMusic = 0;
  int totalSounding = 0;
  for (std::size_t song = 0; song < akseq::codec::snes::kFf6RomSongCount; ++song) {
    const auto decoded = akseq::codec::snes::decodeFf6RomSong(rom, akseq::codec::snes::kFf6RomSongs[song]);
    if (!decoded.ok()) continue;
    ++songsChecked;
    int sounding = 0;
    for (const auto& track : decoded.value.tracks) {
      if (!track.events.empty()) ++sounding;
    }
    totalSounding += sounding;
    if (sounding == 0) ++songsWithNoMusic;
  }
  std::printf("    corpus: %d song(s) decoded, %d channel(s) carrying events, %d song(s) with no music\n",
              songsChecked, totalSounding, songsWithNoMusic);
  check(songsWithNoMusic == 0, "no song in the corpus decodes to an empty sequence");
  check(totalSounding > 500, "and the corpus's channels are populated rather than thinned out");
  if (g_failures == 0) std::printf("ff6_channel_pointers: PASS\n");
  else std::printf("ff6_channel_pointers: %d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
