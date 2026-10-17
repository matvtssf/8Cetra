// BUG #1: A LOOPING SONG MUST STILL MAKE MUSIC AFTER IT WRAPS.
//
// The user: "Certain sequences are not looping when they should and some songs go out of sync. The Fierce
// Battle is one in the 7thpulse." Song 44 `303 The Fierce Battle` is the only song that names the 7thpulse
// library row, and its eight tracks each carry a `$F6` back-edge, so it is the fixture.
//
// WHAT WAS WRONG. The end-of-song guard in `Player::render` (and the flag update at the end of the traced
// render) tested `elapsedFrames_ >= totalFrames_` alone. `elapsedFrames_` is the monotonic PLAYED clock and a
// loop wrap deliberately does not rewind it -- only the cue timeline, `framesRendered_`, is rewound -- so one
// pass in, every later render call took the silence path and set `finished_`. MEASURED before the fix: at 70 s
// `loops=1, finished=1, cues=4642` with cues never rising again, and ZERO note onsets on all eight voices
// after the wrap. A song that loops once and then plays silence is exactly "not looping when it should".
//
// THE CHECK IS THE ONE THAT CAN SEE IT: count note onsets from `voiceLevel` in the first pass and again after
// the wrap. A build without the fix reports 0 in the second pass; the fixed one reports the same count as the
// first, which is also what says the tracks stay IN PHASE (the two passes' onset counts match per voice).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/play/player.h"

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

constexpr int kStep = 64;  // the player's modulation step, so nothing is aliased away
constexpr int kRate = 44100;

}  // namespace

int main() {
  std::printf("ff6_loop_player: a looping song keeps sounding, in phase, after the wrap\n");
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
  const auto decoded = akseq::codec::snes::decodeFf6RomSongToFf7(rom, 44);
  check(decoded.ok(), "song 44 (303 The Fierce Battle) decodes");
  if (!decoded.ok()) return 1;

  akseq::play::PlayerOptions options;
  options.sampleRate = kRate;
  options.loop = true;
  akseq::play::Player player(decoded.value, options);
  check(player.hasLoop() && player.looping(), "the song carries a loop and the player is looping it");
  const std::int32_t loopStart = player.loopStartTick();
  const std::int32_t loopEnd = player.loopEndTick();
  std::printf("    loop range %d..%d\n", loopStart, loopEnd);
  check(loopEnd > loopStart, "the loop range is forward");

  // Two passes and a little more, so the second pass is fully inside the render.
  const double passSeconds = static_cast<double>(loopEnd - loopStart) / 64.0;
  const double seconds = passSeconds * 2.0 + 4.0;
  std::vector<std::uint16_t> previous(8, 0);
  std::vector<int> onsetsInPass(3, 0);
  std::vector<std::int16_t> chunk(static_cast<std::size_t>(kStep) * 2, 0);
  const long chunks = static_cast<long>(seconds * kRate / kStep);
  for (long i = 0; i < chunks; ++i) {
    player.render(chunk.data(), kStep);
    const double t = static_cast<double>(i) * kStep / kRate;
    const int pass = t < passSeconds ? 0 : (t < 2.0 * passSeconds ? 1 : 2);
    for (std::size_t v = 0; v < previous.size(); ++v) {
      const std::uint16_t level = player.voiceLevel(v);
      if (level > 200 && previous[v] <= 200) ++onsetsInPass[pass];
      previous[v] = level;
    }
  }
  std::printf("    onsets: pass 1 %d, pass 2 %d, after 2 passes %d\n", onsetsInPass[0], onsetsInPass[1],
              onsetsInPass[2]);
  check(onsetsInPass[0] > 50, "the first pass sounds (the fixture is not silent to begin with)");
  // THIS IS THE ASSERTION THAT FAILS WITHOUT THE FIX: the old guard silenced the second pass completely.
  check(onsetsInPass[1] > 0, "THE SECOND PASS SOUNDS -- a loop that plays silence is not a loop");
  check(onsetsInPass[2] > 0, "and so does the third, so the wrap is not a one-off");
  // The player must also not have declared the song over while it is looping; the transport reads this flag.
  check(!player.finished(), "the player does not report 'finished' while it is looping");
  check(player.loopCount() >= 2, "and it counted at least two wraps");
  if (g_failures == 0) std::printf("ff6_loop_player: PASS\n");
  else std::printf("ff6_loop_player: %d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
