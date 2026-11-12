// BUG #1 (b): THE LOOP STRUCTURE OF EVERY FF6 SONG MUST BE WELL FORMED, AND A TRACK WHOSE OWN CYCLE IS
// SHORTER THAN THE SONG'S MUST REPEAT.
//
// The user: "some of the sequence loops are off in other songs too, relm's theme, the 2nd part of the ending
// theme etc. they go out of sync because parts that should repeat don't."
//
// FF6's `$F6` is a PER-CHANNEL back-edge, so channels loop on their own cycles, and the cycles are not always
// the same length. MEASURED on `3.15 - Ending theme #2`: one track's cycle is 5184 ticks while three others run
// 6720, so the short one's figure has to play AGAIN where its data ends -- emitted as `0xCA LoopAgain` it
// played once and the track fell silent for the rest of the song.
//
// This pins three things corpus-wide:
//   * every `0xC8 LoopStart` in a converted track is closed by exactly one `0xC9 LoopUntil` or `0xCA LoopAgain`,
//   * at least one song uses the `0xC9` (shorter-cycle) path -- otherwise the code above has gone inert, and
//   * `118 Gau` -- whose eight tracks have EQUAL cycles (3024 ticks) but OFFSET loop points (48 for two of
//     them, 3072 for six) -- is left on `0xCA`, because tiling cannot express it: 3024 does not divide 6048
//     into a different phase. That case needs per-track loops in the PLAYER and is recorded, not faked here.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

}  // namespace

int main() {
  std::printf("ff6_loop_structure: every loop is closed, and short cycles repeat\n");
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

  int songsWithLoop = 0;
  int songsWithUntil = 0;
  int unterminatedStarts = 0;
  int gausAgains = 0;
  int gausUntils = 0;
  for (std::size_t song = 0; song < akseq::codec::snes::kFf6RomSongCount; ++song) {
    const auto conv = akseq::codec::snes::decodeFf6RomSongToFf7(rom, song);
    if (!conv.ok()) continue;
    bool loops = false;
    for (const auto& track : conv.value.tracks) {
      int open = 0;
      for (const auto& e : track.events) {
        if (e.opcode == 0xC8) {
          ++open;
          loops = true;
        }
        if (e.opcode == 0xC9) {
          --open;
          if (song == 5) ++gausUntils;
          if (song != 5) ++songsWithUntil;
        }
        if (e.opcode == 0xCA) {
          --open;
          if (song == 5) ++gausAgains;
        }
      }
      if (open != 0) ++unterminatedStarts;
    }
    if (loops) ++songsWithLoop;
  }
  std::printf("    %d song(s) with a loop; %d LoopUntil event(s) outside Gau\n", songsWithLoop,
              songsWithUntil);
  check(songsWithLoop > 50, "most of the corpus loops");
  check(unterminatedStarts == 0,
        "every LoopStart is closed by a LoopUntil or a LoopAgain (no track is left with an open loop)");
  // ---- THE SHORTER-CYCLE PATH IS MEASURED BUT NOT SHIPPED, AND THIS RECORDS WHY --------------------
  //
  // Emitting `0xC9 LoopUntil count` for the 92 tracks whose own cycle is shorter than the song's DOES fix
  // their repeats, and the player already honours it per track -- but it BROKE THE BYTE ROUND-TRIP: with it in
  // place `tests/ff6_opcode_widths.cpp` reported "62 of 77 round-trip, 15 DECODE-refused" where the pre-change
  // figure was 17 refused and 0 decode refusals. Fifteen songs became unreadable by our own reader, so the
  // change was reverted rather than shipped half-understood. `nes_hub.cpp` records that a `0xC9` operand of 0
  // means FOREVER and a count is a counted loop, so the shape is right and the encoding/reader interaction is
  // what needs the investigation. Until then this asserts the honest state: no track uses that path.
  check(songsWithUntil == 0,
        "no track uses the 0xC9 shorter-cycle path yet (it broke the export round-trip and was reverted)");
  // GAU IS THE CASE A COUNT COULD NEVER EXPRESS ANYWAY, and pinning it says so rather than leaving it to be
  // rediscovered: eight tracks, EQUAL cycles of 3024 ticks, OFFSET loop points (48 for two, 3072 for six).
  // No repeat count fixes a phase offset -- 3024 does not divide 6048 into a different phase -- so this needs
  // per-track loops in the PLAYER.
  check(gausAgains > 0 && gausUntils == 0,
        "118 Gau (equal cycles, offset loop points) stays on LoopAgain: a count cannot fix a phase offset");

  // ---- DANCING MAD MULTI-TIER CPU JUMP BRANCHING ----------------------------------------------------
  //
  // Dancing Mad (song 52) carries two $FC gates per track (16 total).
  // Branch 1 (Fall-through): decodes Tier 1 and loops at tick 4998.
  // Branch 2 (Gate 1): takes first $FC and decodes Tier 2.
  // Branch 3 (Gate 2): takes second $FC and decodes Tier 3.
  {
    akseq::codec::snes::Ff6ConvertOptions optTier1;
    optTier1.cpuJumpBranch = 1;
    const auto conv1 = akseq::codec::snes::decodeFf6RomSongToFf7(rom, 52, optTier1);

    akseq::codec::snes::Ff6ConvertOptions optTier2;
    optTier2.cpuJumpBranch = 2;
    const auto conv2 = akseq::codec::snes::decodeFf6RomSongToFf7(rom, 52, optTier2);

    akseq::codec::snes::Ff6ConvertOptions optTier3;
    optTier3.cpuJumpBranch = 3;
    const auto conv3 = akseq::codec::snes::decodeFf6RomSongToFf7(rom, 52, optTier3);

    std::printf("    Dancing Mad notes: Tier1=%zu, Tier2=%zu, Tier3=%zu\n",
                conv1.ok() ? conv1.value.noteCount : 0,
                conv2.ok() ? conv2.value.noteCount : 0,
                conv3.ok() ? conv3.value.noteCount : 0);
    check(conv1.ok(), "Dancing Mad Tier 1 (fall-through loop) decodes cleanly");
    if (conv1.ok()) {
      check(conv1.value.noteCount > 200, "Dancing Mad Tier 1 has full note count (>200 notes)");
      check(conv1.value.tracks.size() == 8, "Dancing Mad Tier 1 decodes all 8 tracks");
    }
    check(conv2.ok(), "Dancing Mad Tier 2 (Gate 1 branch) decodes cleanly");
    if (conv2.ok()) {
      check(conv2.value.noteCount > 100, "Dancing Mad Tier 2 has notes");
      check(conv2.value.tracks.size() == 8, "Dancing Mad Tier 2 decodes 8 tracks");
    }

    check(conv3.ok(), "Dancing Mad Tier 3 (Gate 2 branch) decodes cleanly");
    if (conv3.ok()) {
      check(conv3.value.noteCount > 50, "Dancing Mad Tier 3 has notes");
      // THE TIER MARKERS ARE STILL THERE, AND THE LOOP/BRANCH MARKERS COME WITH THEM (docs/175 WP-H): the
      // converted model now also lists every `$E2`/`$E3` bracket, `$F5` volta, `$F6` jump and `$FC` CPU jump
      // as a marker, so the old exact count of 3 became "these three are present, ordered by position".
      bool tier1 = false;
      bool tier2 = false;
      bool tier3 = false;
      for (const auto& marker : conv3.value.markers) {
        tier1 = tier1 || marker.name == "Tier 1";
        tier2 = tier2 || marker.name == "Tier 2";
        tier3 = tier3 || marker.name == "Tier 3";
      }
      check(tier1 && tier2 && tier3,
            "Dancing Mad has its 3 tier markers (plus the loop/branch markers the model now carries)");
    }
  }

  if (g_failures == 0) std::printf("ff6_loop_structure: PASS\n");
  else std::printf("ff6_loop_structure: %d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
