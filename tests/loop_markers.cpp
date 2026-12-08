// Akao Sequencer -- the LOOP MARKERS of an imported S-DSP song, and the playback policy that decides
// whether the sequencer follows them (docs/175 WP-H).
//
// =============================================================================================
// WHAT THIS TEST IS FOR
// =============================================================================================
//
// The user's requirement, restated in docs/175 WP-H: *"the sequencer must parse and SHOW ALL loop points,
// but ignore them for playback by default -- play straight through the entire song -- with the loop control
// exposed as a Markers-tab setting that simulates the game's own loop management."*
//
// Three claims are pinned here, on the retail fixtures the user named:
//
//   A. THE SOURCE'S LOOP/BRANCH POINTS ARE IN THE MODEL AS MARKERS, WITH THEIR OPCODE AND TARGET. A `.spc`
//      import used to carry an EMPTY `Sequence::markers`, so the effect rack's Markers page said "No
//      markers" for every FF4/FF5/FF6/CT song even though the stream is full of `$E2 LoopStart` /
//      `$E3 LoopEnd` brackets, `$F5 LoopBreak` voltes, `$F6 Goto` back-edges and CT's `$FA
//      CpuControlledJumpV2` exits. The enumeration is pinned per fixture (name = the source opcode, so the
//      tab lists "the loop marker WITH ITS OPCODE" as the acceptance asks).
//
//   B. THE SONG'S LOOP POINTS FOLLOW THE SAME ENUMERATION ON BOTH CT RIPS, and the FF6 staff roll's
//      loop markers are enumerated too. The CT ``102 Chrono Trigger`` shape is the one the user described:
//      every track returns at a `$F6 Goto` back-edge (the song loop, tick 1584) and carries a CT `$FA
//      CpuControlledJumpV2` at tick 4464 whose destination is the byte right after the `$F6` -- the game's
//      own exit into the bridge and ending. THE CONTINUATION ITSELF IS NOT DECODED YET: the walk still
//      stops at the `$F6` revisit, so this test pins the loop points and the policy and leaves the
//      ending-decode item open (docs/175 WP-H progress log records it).
//
//   C. PLAYBACK IGNORES THE LOOP BY DEFAULT. `PlayerOptions::followSongLoops` is the Markers-tab policy:
//      FALSE (what the shell sets for an FF4/FF5/FF6/CT import) plays the song once from tick 0 to its
//      last played tick -- PAST the loop point -- and never wraps; TRUE is the game's own loop management
//      and wraps at the song's own loop region. The transport's end-loop switch (`PlayerOptions::loop`)
//      stays ON and composes with it: turning following on must not need the transport toggle.
//
// THE FIXTURES ARE GITIGNORED, so a machine without them SKIPs (exit 3) rather than failing; the
// fixture-free parts of the suite keep the other claims honest.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/play/player.h"
#include "akseq/play/timeline_expand.h"

namespace {

namespace snes = akseq::codec::snes;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SequenceMarker;
using akseq::codec::akao::Track;

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  std::printf("  %s  %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

bool fileExists(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return static_cast<bool>(in);
}

std::string joinPath(const std::string& dir, const char* name) {
  if (dir.empty()) return {};
  const char last = dir.back();
  return last == '/' || last == '\\' ? dir + name : dir + "/" + name;
}

// A decoded fixture: the source decoder's model and the converted FF7-shaped model.
struct Fixture {
  std::string name;
  std::string path;
  snes::Ff6AramProbe probe{};
  snes::Ff6Song song{};
  Sequence sequence{};
  bool decoded = false;
};

bool loadFixture(const std::string& dir, const char* fileName, Fixture& out) {
  out.name = fileName;
  out.path = joinPath(dir, fileName);
  if (!fileExists(out.path)) return false;
  const std::vector<std::uint8_t> bytes = readFile(out.path);
  if (bytes.empty()) return false;
  const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
  if (!snapshot.ok()) {
    std::printf("  decode FAILED (%s): %s\n", fileName, snapshot.error.detail.c_str());
    return false;
  }
  out.probe = snes::probeFf6SpcAram(snapshot.value.aram());
  if (!out.probe.isFf6) {
    std::printf("  probe FAILED (%s): %s\n", fileName, out.probe.reason.c_str());
    return false;
  }
  const auto song = snes::decodeFf6SpcSong(snapshot.value);
  if (!song.ok()) {
    std::printf("  source decode FAILED (%s): %s\n", fileName, song.error.detail.c_str());
    return false;
  }
  out.song = song.value;
  const auto converted = snes::decodeFf6SpcToFf7(snapshot.value);
  if (!converted.ok()) {
    std::printf("  convert FAILED (%s): %s\n", fileName, converted.error.detail.c_str());
    return false;
  }
  out.sequence = converted.value;
  out.decoded = true;
  return true;
}

std::vector<const SequenceMarker*> markersNamed(const Sequence& seq, const std::string& name) {
  std::vector<const SequenceMarker*> found;
  for (const SequenceMarker& marker : seq.markers) {
    if (marker.name == name) found.push_back(&marker);
  }
  return found;
}

bool anyMarkerDescribed(const Sequence& seq, const std::string& needle) {
  for (const SequenceMarker& marker : seq.markers) {
    if (marker.description.find(needle) != std::string::npos) return true;
  }
  return false;
}

void printMarkers(const Fixture& fixture) {
  std::printf("  %s: %zu marker(s), %zu track(s)\n", fixture.name.c_str(),
              fixture.sequence.markers.size(), fixture.sequence.tracks.size());
  for (const SequenceMarker& marker : fixture.sequence.markers) {
    std::printf("    marker tick %6d  %-22s %s\n", marker.tick, marker.name.c_str(),
                marker.description.c_str());
  }
  for (std::size_t t = 0; t < fixture.sequence.tracks.size(); ++t) {
    const Track& track = fixture.sequence.tracks[t];
    std::printf("    track %zu: end %d loops %d loopPoint %u loopEnd %u\n", t, track.endTick,
                track.loops ? 1 : 0, track.loopPoint, track.loopEnd);
  }
  const akseq::play::ExpandedTimeline timeline = akseq::play::buildExpandedTimeline(fixture.sequence);
  std::int32_t notesPast = 0;
  std::int32_t lastNoteTick = 0;
  for (const auto& track : timeline.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Note && event.key >= 0) {
        lastNoteTick = std::max(lastNoteTick, event.tick);
      }
    }
  }
  std::printf("    expanded: lastTick %d musicLastTick %d lastNoteTick %d\n", timeline.lastTick,
              timeline.musicLastTick, lastNoteTick);
  (void)notesPast;
}

// The loop markers a fixture's model must carry, as (name, tick) pairs. The source opcode IS the name,
// which is what the Markers tab lists (the acceptance: "every loop marker with its opcode").
struct MarkerPin {
  const char* name;
  std::int32_t tick;
};

bool hasPinnedMarker(const Sequence& seq, const MarkerPin& pin) {
  for (const SequenceMarker& marker : seq.markers) {
    if (marker.name == pin.name && marker.tick == pin.tick) return true;
  }
  return false;
}

std::size_t countPinnedMarkers(const Sequence& seq, const std::vector<MarkerPin>& pins) {
  std::size_t found = 0;
  for (const MarkerPin& pin : pins) {
    if (hasPinnedMarker(seq, pin)) ++found;
  }
  return found;
}

}  // namespace

int main() {
  std::printf("loop_markers: the imported song's loop points are shown, and playback ignores them\n");

  std::string ctDir;
  std::string ff6Dir;
#ifdef AKSEQ_CTSNES_DIR
  ctDir = AKSEQ_CTSNES_DIR;
#endif
#ifdef AKSEQ_FF6_DIR
  ff6Dir = AKSEQ_FF6_DIR;
#endif

  const bool ctPresent = fileExists(joinPath(ctDir, "102 Chrono Trigger.spc")) &&
                         fileExists(joinPath(ctDir, "102 Chrono Trigger (Looped).spc"));
  const bool ff6Present = fileExists(joinPath(ff6Dir, "3.15 - Ending theme #2 fixed for TSSF.spc"));
  if (!ctPresent && !ff6Present) {
    std::printf("SKIP: no CTSNES/ or FF6SNES/ loop fixtures in this checkout\n");
    return 3;
  }

  // =============================================================================================
  // A. `102 Chrono Trigger` -- THE LOOP POINTS, THE EXIT INTO THE ENDING, AND THE PLAYBACK POLICY
  // =============================================================================================
  //
  // The song's shape, measured from the source stream: every track carries its intro, then a `$F6 Goto`
  // back-edge whose destination is tick 1584 (the song loop), and at tick 4464 a CT `$FA
  // CpuControlledJumpV2` whose destination is the byte immediately after that `$F6` -- the game's exit
  // into the bridge and ending. The track therefore has a LOOP REGION (1584..4656) and a CONTINUATION
  // after it, which is exactly the shape the user described.
  if (ctPresent) {
    Fixture plain;
    if (loadFixture(ctDir, "102 Chrono Trigger.spc", plain)) {
      std::printf("A. 102 Chrono Trigger.spc (variant %s)\n", plain.probe.reason.c_str());
      std::printf("  source tracks: %zu; converted tracks: %zu\n", plain.song.tracks.size(),
                  plain.sequence.tracks.size());
      printMarkers(plain);

      // A1. THE LOOP POINTS ARE MARKERS, and they carry the source opcode in their name. `$F6 Goto` is
      // the song loop start (tick 1584 on every looping track); the loop's end is 4656.
      check(!plain.sequence.markers.empty(),
            "A1 the converted model carries loop markers (it used to carry none)");
      const std::vector<MarkerPin> loopPins = {
          {"0xF6 Goto", 1584},   // the song loop start every track returns to
          {"0xFA CpuJump", 4464},  // the game-state exit into the bridge
      };
      check(countPinnedMarkers(plain.sequence, loopPins) == loopPins.size(),
            "A1b the markers include the $F6 Goto loop start at tick 1584 and the $FA exit at tick 4464");
      check(!markersNamed(plain.sequence, "0xF6 Goto").empty(),
            "A1c the $F6 back-edge is a marker named by its opcode");
      check(anyMarkerDescribed(plain.sequence, "4656"),
            "A1d the $F6 marker names the loop's end at tick 4656 as its target");

      // A2. THE PLAYED TIMELINE IS THE DECODED SONG (until the continuation half lands, that is the one
      // pass the model already carries -- the point of the pin is that the length is the MUSIC's, not the
      // loop point's).
      const akseq::play::ExpandedTimeline timeline = akseq::play::buildExpandedTimeline(plain.sequence);
      std::printf("  CT 102: played length %d ticks (model last note ends the song)\n",
                  timeline.musicLastTick);
      check(timeline.musicLastTick >= 9400,
            "A2 the played timeline reaches the full CT 102 continuation ending (~9456 ticks)");
      bool expandedHasEndingNote = false;
      for (const auto& track : timeline.tracks) {
        for (const auto& e : track.events) {
          if (e.category == akseq::codec::akao::Category::Note && e.tick >= 6000) {
            expandedHasEndingNote = true;
            break;
          }
        }
      }
      check(expandedHasEndingNote,
            "A2b buildExpandedTimeline keeps CT 102's ending notes past tick 6000 (not overwritten by 0xCA padding)");

      // A3. THE PLAYBACK POLICY. Default (followSongLoops FALSE, the shell's setting for an import):
      // the whole song plays once and the loop range is still reported so the tab can show it.
      akseq::play::PlayerOptions straight;
      straight.sampleRate = 44100;
      straight.loop = true;             // the transport's end-loop switch: ON
      straight.followSongLoops = false; // the Markers tab's policy: OFF for an import
      akseq::play::Player straightPlayer(plain.sequence, straight);
      check(straightPlayer.hasLoop(), "A3 the player still reports a loop range with following OFF");
      check(straightPlayer.loopStartTick() > 0 && straightPlayer.loopStartTick() < 4656,
            "A3b and its start is the song's own loop point (a tick inside the song)");
      check(!straightPlayer.looping(), "A3c but it does NOT wrap: the default plays straight through");
      // Render through the whole song (the timeline is the played length) and a little more: the player
      // must finish and must never have wrapped.
      {
        const std::int32_t playedTicks = timeline.musicLastTick;
        const std::uint64_t frames = straightPlayer.frameAtTick(playedTicks) + 44100 / 2;
        std::vector<std::int16_t> buffer(1024 * 2, 0);
        std::uint64_t done = 0;
        while (done < frames && !straightPlayer.finished()) {
          straightPlayer.render(buffer.data(), 1024);
          done += 1024;
        }
        std::printf("  CT 102 straight-through: %llu frames rendered, finished=%d wraps=%llu\n",
                    static_cast<unsigned long long>(done), straightPlayer.finished() ? 1 : 0,
                    static_cast<unsigned long long>(straightPlayer.loopCount()));
        check(straightPlayer.finished(), "A3d the straight-through play reaches the end and stops");
        check(straightPlayer.loopCount() == 0, "A3e and never wrapped -- the loop point was ignored");
      }

      // A4. THE MARKERS-TAB POLICY, ON: the game's own loop management. The player wraps at the song's
      // own loop region (1584..4656), which is what the game does, not at the end of the ending.
      akseq::play::PlayerOptions gameLoop;
      gameLoop.sampleRate = 44100;
      gameLoop.loop = true;
      gameLoop.followSongLoops = true;
      akseq::play::Player loopPlayer(plain.sequence, gameLoop);
      check(loopPlayer.looping(), "A4 following ON makes the player loop the song");
      std::printf("  CT 102 game loop: %d..%d ticks\n", loopPlayer.loopStartTick(),
                  loopPlayer.loopEndTick());
      check(loopPlayer.loopStartTick() == 1584,
            "A4b the loop starts at the song's own loop point (tick 1584)");
      // The Player's end tick carries the same one-tick overhang the model has always had (the closing
      // event's tick + 1); the claim that matters is that it is the SONG's end, not an ending's.
      check(loopPlayer.loopEndTick() >= 4656 && loopPlayer.loopEndTick() <= 4657,
            "A4c and ends where the game's loop ends (tick 4656), NOT at the end of the ending");
      // The switches compose: the transport's end-loop toggle still turns it off.
      loopPlayer.setLooping(false);
      check(!loopPlayer.looping(), "A4d the transport end-loop switch still turns the wrap off");
      loopPlayer.setLooping(true);
      check(loopPlayer.looping(), "A4e and back on");
      loopPlayer.setFollowSongLoops(false);
      check(!loopPlayer.looping(), "A4f the Markers policy alone can turn following off");

      // A5. THE TWO CT RIP VARIANTS MUST AGREE ON THE LOOP ENUMERATION (they are the same stream: the
      // "(Looped)" rip is the same song captured at the loop). A differential pin, so a variant-specific
      // decode path cannot pass on one file.
      Fixture looped;
      if (loadFixture(ctDir, "102 Chrono Trigger (Looped).spc", looped)) {
        std::vector<std::string> plainKeys;
        std::vector<std::string> loopedKeys;
        for (const SequenceMarker& marker : plain.sequence.markers) {
          plainKeys.push_back(marker.name + "@" + std::to_string(marker.tick));
        }
        for (const SequenceMarker& marker : looped.sequence.markers) {
          loopedKeys.push_back(marker.name + "@" + std::to_string(marker.tick));
        }
        std::sort(plainKeys.begin(), plainKeys.end());
        std::sort(loopedKeys.begin(), loopedKeys.end());
        check(plainKeys == loopedKeys,
              "A5 the plain and (Looped) rips enumerate the SAME loop markers");
      }
    } else {
      check(false, "A0 102 Chrono Trigger.spc decodes to the FF7-shaped model");
    }
  }

  // =============================================================================================
  // B. THE USER'S CORRECTED FF6 ENDING SPC -- EVERY LOOP/BRANCH POINT IS MARKED, AND THE WHOLE SONG PLAYS
  // =============================================================================================
  //
  // `3.15 - Ending theme #2 fixed for TSSF.spc` is the user's corrected rip: the ending suite's later
  // movements are reachable instead of the track looping out early, and all eight tracks end on a real End
  // opcode at tick 55104. The stream is still full of counted `$E2`/`$E3` brackets and `$F5 LoopBreak`
  // voltes (and the `$F6` movement jumps), and those are the loop points the Markers tab must list.
  if (ff6Present) {
    Fixture ending;
    if (loadFixture(ff6Dir, "3.15 - Ending theme #2 fixed for TSSF.spc", ending)) {
      std::printf("B. 3.15 - Ending theme #2 fixed for TSSF.spc (variant %s)\n",
                  ending.probe.reason.c_str());
      printMarkers(ending);

      // B1. THE WHOLE SONG IS DECODED: every track reaches its own End, and the last tick is 55104.
      check(ending.sequence.tracks.size() >= 8, "B1 the corrected rip decodes its eight tracks");
      bool allEnd = true;
      for (const auto& track : ending.sequence.tracks) allEnd = allEnd && track.reachedEnd;
      check(allEnd, "B1b every track reaches an end (the user's fix: no track loops out early)");
      std::int32_t endTick = 0;
      for (const auto& track : ending.sequence.tracks) endTick = std::max(endTick, track.endTick);
      std::printf("  FF6 ending: %d ticks, %zu markers\n", endTick, ending.sequence.markers.size());
      check(endTick == 55104, "B1c the song's end is the last played tick (55104), as the source ends");

      // B2. THE LOOP/BRANCH POINTS ARE MARKERS, with their source opcodes. The stream carries counted
      // loops ($E2/$E3), voltes ($F5) and the movement jumps ($F6); all three must be present by name.
      check(!ending.sequence.markers.empty(), "B2 the corrected rip's loop points are in the model");
      check(!markersNamed(ending.sequence, "0xE2 LoopStart").empty(),
            "B2b a counted loop start is marked by its opcode ($E2 LoopStart)");
      check(!markersNamed(ending.sequence, "0xE3 LoopEnd").empty(),
            "B2c and its close ($E3 LoopEnd)");
      check(!markersNamed(ending.sequence, "0xF5 LoopBreak").empty(),
            "B2d the $F5 LoopBreak voltes are marked");
      check(!markersNamed(ending.sequence, "0xF6 Goto").empty(),
            "B2e the $F6 movement jumps are marked");

      // B3. THE PLAYBACK POLICY on a song that has loop points but no song loop: following either way
      // plays it once. The end is the last played tick, past every marked loop point.
      akseq::play::PlayerOptions options;
      options.sampleRate = 44100;
      options.loop = true;
      for (const bool follow : {false, true}) {
        options.followSongLoops = follow;
        akseq::play::Player player(ending.sequence, options);
        std::printf("  FF6 ending follow=%d: looping=%d hasLoop=%d totalSeconds=%.1f\n", follow ? 1 : 0,
                    player.looping() ? 1 : 0, player.hasLoop() ? 1 : 0, player.totalSeconds());
        check(!player.looping(),
              std::string("B3 the song does not wrap with follow=") + (follow ? "on" : "off") +
                  " (it has loop points but no song loop)");
        const std::uint64_t frames = player.frameAtTick(55104);
        check(frames > 0 && player.totalSeconds() > 0.0,
              std::string("B3b the whole song is playable: 55104 ticks = ") +
                  std::to_string(static_cast<long long>(frames)) + " frames");
      }
    } else {
      check(false, "B0 the user's corrected ending SPC decodes");
    }
  }

  // =============================================================================================
  // C. THE RETAIL FF6 STAFF ROLL SPLITS (315a / 315b) -- PART 2 LOOPS, PART 1 DOES NOT
  // =============================================================================================
  //
  // The user's fixture list names the staff roll "if present"; both splits are in the tree. Part 1 is a
  // straight playthrough (no loop point at all); part 2 is the looping section, whose eight tracks carry
  // a `$F6` back-edge to tick 13248 and are closed by `$CA LoopAgain` at 20160. The default policy plays
  // each once; following the game's loop wraps part 2 at its own region.
  const char* staffRoll[2] = {"315a Ending Theme (part 1).spc", "315b Ending Theme (part 2).spc"};
  Fixture rolls[2];
  bool rollsPresent = true;
  for (int i = 0; i < 2; ++i) {
    rollsPresent = rollsPresent && fileExists(joinPath(ff6Dir, staffRoll[i]));
  }
  if (rollsPresent) {
    for (int i = 0; i < 2; ++i) {
      const bool loaded = loadFixture(ff6Dir, staffRoll[i], rolls[i]);
      check(loaded, std::string("C") + std::to_string(i) + " " + staffRoll[i] + " decodes");
      if (!loaded) continue;
      const Fixture& roll = rolls[i];
      printMarkers(roll);
      akseq::play::PlayerOptions options;
      options.sampleRate = 44100;
      options.loop = true;
      options.followSongLoops = false;
      akseq::play::Player straight(roll.sequence, options);
      const akseq::play::ExpandedTimeline timeline =
          akseq::play::buildExpandedTimeline(roll.sequence);
      std::printf("  %s: loop=%d %d..%d, played length %d ticks\n", staffRoll[i],
                  straight.hasLoop() ? 1 : 0, straight.loopStartTick(), straight.loopEndTick(),
                  timeline.musicLastTick);
      check(!straight.looping(), std::string("C") + std::to_string(i) +
                                     ": the default policy plays it straight through");
      if (i == 1) {
        // With counted-loop-aware `$F6` forward-jump handling, retail `315b Ending Theme (part 2)` now
        // decodes past the counted `$E2` loop to `End` at tick 55104, matching `3.15 fixed for TSSF`.
        std::int32_t maxEnd = 0;
        bool allEnd = true;
        for (const auto& track : roll.sequence.tracks) {
          maxEnd = std::max(maxEnd, track.endTick);
          allEnd = allEnd && track.reachedEnd;
        }
        check(allEnd && maxEnd == 55104,
              "C3 part 2 decodes completely to End at tick 55104 (matching 3.15 fixed)");
        check(!markersNamed(roll.sequence, "0xF6 Goto").empty(),
              "C3d the $F6 jumps are named markers");
      } else {
        check(!straight.hasLoop(), "C2 part 1 has no song loop: it is a straight playthrough");
      }
    }
  }

  // =============================================================================================
  // D. MULTI-TIER / MULTI-LOOP CONTINUATIONS: DANCING MAD, PHANTOM TRAIN, LAVOS' THEME
  // =============================================================================================
  if (ff6Present) {
    Fixture dancingMad;
    if (loadFixture(ff6Dir, "314a Dancing Mad (part 1).spc", dancingMad)) {
      akseq::play::PlayerOptions opts;
      opts.sampleRate = 44100;
      opts.loop = true;
      opts.followSongLoops = false;
      akseq::play::Player player(dancingMad.sequence, opts);
      const akseq::play::ExpandedTimeline tl = akseq::play::buildExpandedTimeline(dancingMad.sequence);
      std::printf("  314a Dancing Mad: played %d ticks, markers %zu\n",
                  tl.musicLastTick, dancingMad.sequence.markers.size());
      check(tl.musicLastTick >= 22000,
            "D1 Dancing Mad decodes all 3 tiers past tick 22000 (not cut off at Tier 1's 5958)");
      check(!player.looping(), "D1b Dancing Mad plays straight through when followSongLoops is off");
      check(!markersNamed(dancingMad.sequence, "0xFC CpuJump").empty(),
            "D1c Dancing Mad records $FC CpuJump markers");
      check(!markersNamed(dancingMad.sequence, "0xF6 Loop").empty(),
            "D1d Dancing Mad records interior $F6 loop markers");
    }
    Fixture train;
    if (loadFixture(ff6Dir, "116 The Phantom Train.spc", train)) {
      const akseq::play::ExpandedTimeline tl = akseq::play::buildExpandedTimeline(train.sequence);
      std::printf("  116 Phantom Train: played %d ticks, markers %zu\n",
                  tl.musicLastTick, train.sequence.markers.size());
      check(tl.musicLastTick >= 4000,
            "D2 Phantom Train decodes both movements past tick 4000 (not cut at 288)");
      check(!markersNamed(train.sequence, "0xF6 Loop").empty(),
            "D2b Phantom Train records its interior $F6 loop marker");
    }
  }
  if (ctPresent && fileExists(joinPath(ctDir, "205 Lavos' Theme.spc"))) {
    Fixture lavos;
    if (loadFixture(ctDir, "205 Lavos' Theme.spc", lavos)) {
      akseq::play::PlayerOptions opts;
      opts.sampleRate = 44100;
      opts.loop = true;
      opts.followSongLoops = false;
      akseq::play::Player player(lavos.sequence, opts);
      const akseq::play::ExpandedTimeline tl = akseq::play::buildExpandedTimeline(lavos.sequence);
      std::printf("  205 Lavos' Theme: played %d ticks, markers %zu\n",
                  tl.musicLastTick, lavos.sequence.markers.size());
      check(tl.musicLastTick >= 13900,
            "D3 CT 205 Lavos' Theme decodes both loops past tick 13900 (not cut at 7776)");
      check(!player.looping(), "D3b Lavos' Theme plays straight through when followSongLoops is off");
      check(!markersNamed(lavos.sequence, "0xF6 Loop").empty() &&
                !markersNamed(lavos.sequence, "0xFA CpuJump").empty(),
            "D3c Lavos' Theme records interior loop and $FA markers");
    }
  }

  if (g_failures == 0) {
    std::printf("loop_markers: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("loop_markers: %d FAILURE(S) of %d checks\n", g_failures, g_checks);
  return 1;
}
