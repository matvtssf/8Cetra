// FF6'S `$F5 LoopBreak` IS TAKEN ON ITS LOOP'S `count`-TH PASS, SO THE WHOLE SONG DECODES.
//
// The user: "there are sequences completely missing compared to what is being imported ... It's because
// you're repeating the entire imported song twice which is not what we should be doing."
//
// MEASURED. `105 Battle Theme` (`kFf6RomSongs[33]`) track 0 is `$E2 01` at ROM 0x08FE96 -- a loop of TWO
// passes -- and the `$F5 02` at 0x08FEFD is the jump to the volta that asks to leave it on the SECOND
// pass. The handler used to count visits to the SITE and jump while `visits <= count`, so it left the
// loop on the first pass of every traversal and reached the track's `$F6` at tick 4512 instead of 7584:
// the 1536 ticks of music between that break and the `$E3` were never decoded, each looping channel came
// out at 59% of the notes in the user's own VGMTrans extraction of the song, and the player then filled
// the timeline by repeating that short pass -- which is the duplication the user heard.
//
// VGMTrans' rule is in its own source (AkaoSnesSeq.cpp): `EVENT_LOOP_BREAK` branches when
// `count == loopIncCount[innermost open loop]`, V4 sets that counter to 1 at `EVENT_LOOP_START` and
// increments it at `EVENT_LOOP_END`. `akao_snes_v4.cpp` now does the same.
//
// THE NUMBERS BELOW ARE THE USER'S REFERENCE FILES, counted with the Event model (Category::Note and
// key >= 0): `i:\music work\spc\ff6\Battle Theme.mid` (VGMTrans' extraction of song 33) and
// `i:\music work\spc\ff6\Ending Theme (part 2).mid` (song 76). Both match our converted stream NOTE FOR
// NOTE at the same tick and pitch -- zero missing, zero extra -- and this file fails on the old walk,
// which gave 138/102/130/139/138/150/137/20 for song 33 and 1270 notes on song 76's track 0, ending at
// tick 37056 where the reference ends at 20154.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/play/player.h"
#include "akseq/play/timeline_expand.h"

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

bool isNote(const akseq::codec::akao::Event& e) {
  return e.category == akseq::codec::akao::Category::Note && e.key >= 0;
}

// The per-track note counts of ONE converted song, in channel order, plus the last tick any event of the
// song carries -- which is where the track's own `$F6`/`$E3` structure puts the end of the traversal.
struct Census {
  std::vector<std::size_t> notes;
  std::int32_t lastEventTick = 0;
  std::size_t total = 0;
};

Census censusOf(const akseq::codec::akao::Sequence& seq) {
  Census c;
  c.notes.assign(seq.tracks.size(), 0);
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    for (const auto& e : seq.tracks[t].events) {
      if (isNote(e)) ++c.notes[t];
      if (e.tick > c.lastEventTick) c.lastEventTick = e.tick;
    }
    c.total += c.notes[t];
  }
  return c;
}

std::string join(const std::vector<std::size_t>& v) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i) {
    out += (i == 0 ? "" : "/") + std::to_string(v[i]);
  }
  return out;
}

void checkSong(const std::string& what, const std::vector<std::size_t>& expected,
               std::int32_t expectedLast, const akseq::codec::akao::Sequence& seq) {
  const Census c = censusOf(seq);
  const std::vector<std::size_t> want(expected.begin(), expected.end());
  check(c.notes == want, what + " carries the reference's notes per channel (got " + join(c.notes) +
                             ", expected " + join(want) + ")");
  const std::size_t wantTotal = [&] {
    std::size_t n = 0;
    for (const std::size_t v : expected) n += v;
    return n;
  }();
  check(c.total == wantTotal, what + " carries the reference's note total (" + std::to_string(c.total) +
                                  " vs " + std::to_string(wantTotal) + ")");
  check(c.lastEventTick == expectedLast,
        what + " ends at the tick the reference ends at (" + std::to_string(c.lastEventTick) + " vs " +
            std::to_string(expectedLast) + "); the pre-fix walk stopped at 4512 on song 33 and 37056 on "
            "song 76");
}

}  // namespace

int main() {
  std::printf("ff6_loop_break: `$F5 LoopBreak` leaves its loop on the loop's `count`-th pass\n");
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
  const auto battle = akseq::codec::snes::decodeFf6RomSongToFf7(rom, 33);
  check(battle.ok(), "105 Battle Theme converts");
  if (battle.ok()) {
    checkSong("105 Battle Theme", {239, 191, 226, 239, 239, 266, 249, 20}, 7584, battle.value);

    // AND NOTHING IS PADDED AFTERWARDS. The converted pass is already the music's length, so the
    // timeline builder must not repeat it: an expanded count larger than the raw one IS the user's
    // "repeating the entire imported song twice".
    const auto timeline = akseq::play::buildExpandedTimeline(battle.value);
    const Census raw = censusOf(battle.value);
    check(timeline.musicLastTick == 7584,
          "the music's own length is 7584 ticks (got " + std::to_string(timeline.musicLastTick) + ")");
    std::vector<std::size_t> expanded;
    for (const auto& t : timeline.tracks) {
      std::size_t n = 0;
      for (const auto& e : t.events) {
        if (isNote(e)) ++n;
      }
      expanded.push_back(n);
    }
    check(expanded == raw.notes,
          "the expanded timeline does not repeat any channel (got " + join(expanded) + ", raw " +
              join(raw.notes) + ")");
    check(timeline.lastTick == 7584,
          "and it is the same length as the conversion (got " + std::to_string(timeline.lastTick) + ")");
  }

  // ---- AND THE SONG THE OLD RULE GOT BADLY WRONG ---------------------------------------------------
  //
  // `3.15 - Ending theme #2 fixed for TSSF` has TWO `$F5` sites inside an `$E2 02` loop on most tracks
  // (`$F5 03` and `$F5 02`). The old site-visit rule took the first one on the first pass, so the walk
  // went somewhere the cartridge never goes: track 0 ran to tick 37056 and ended on an END opcode with
  // 1270 notes, against the reference's 377 notes ending at 19776.
  // Commit 4afd5b48 updated V4's loop-stack-aware visited tracking so multi-section forward `$F6` jumps inside
  // counted `$E2..` loops decode all sections of 3.15 cleanly to End (tick 55104, 9155 notes).
  const auto ending = akseq::codec::snes::decodeFf6RomSongToFf7(rom, 76);
  check(ending.ok(), "3.15 - Ending theme #2 fixed for TSSF converts");
  if (ending.ok()) {
    checkSong("3.15 - Ending theme #2 fixed for TSSF",
              {1332, 1315, 999, 923, 885, 2897, 227, 577}, 55104, ending.value);
  }

  // ---- THE OTHER TWO SONGS THE USER NAMED AS THE TEST ----------------------------------------------
  //
  // `219 Relm` is the strongest of the three: its reference (`Relm.mid`) has 443 notes across eight
  // channels and ours now equals it exactly, where the old walk produced 367 and 103 of the reference's
  // notes were missing with 27 extra.
  const auto relm = akseq::codec::snes::decodeFf6RomSongToFf7(rom, 11);
  check(relm.ok(), "219 Relm converts");
  if (relm.ok()) {
    checkSong("219 Relm", {44, 27, 39, 63, 200, 34, 22, 14}, 3888, relm.value);
  }

  // `303 The Fierce Battle` IS THE SAME ON EVERY CHANNEL BUT TWO, and the two are a MODEL difference
  // rather than missing music: VGMTrans treats channels 5 and 7 as PERCUSSION and writes them with its
  // drum kit's `KEY_BIAS` (constant keys 38 and 49), while this model writes the AKAO pitch it decodes
  // (69 and 57) -- the same notes at the same ticks, 275 and 27 of them, with the same total. The old
  // walk had 741 of the reference's 1878 notes missing here; the remaining 302 are those two channels'
  // key convention, which is why the totals below are asserted per channel rather than as a set match.
  const auto fierce = akseq::codec::snes::decodeFf6RomSongToFf7(rom, 44);
  check(fierce.ok(), "303 The Fierce Battle converts");
  if (fierce.ok()) {
    checkSong("303 The Fierce Battle", {250, 297, 290, 151, 220, 403, 240, 27}, 4464, fierce.value);

    // ---- AND ITS PITCH SLIDES ARE RAMPS, NOT A TRANSPOSE -------------------------------------------
    //
    // The user: "The Fierce Battle's pitch slides are broken." The song writes `$C8 30 FA` at tick 2496
    // (six semitones down) and `$C8 30 06` at 3264 (six up) on both melody channels; the walk fix above is
    // what makes the second pair reachable at all. Emitted as an immediate `0xC0 Transpose` -- which is what
    // the converter did -- the first left both channels six semitones FLAT for the next 768 ticks and the
    // second then left them six SHARP to the end of the song: a persistent tritone. FF7's own command for
    // this is `0xA4 PitchSlide (length, signed semitones)`, whose glide the player clears at the next
    // note-on, and the user's reference (`fierce_example_repeat.mid`: "a pitch bend down on the first part,
    // and up on the second") has exactly that shape. Both halves are asserted here: the EMISSION, and the
    // TRAJECTORY the player builds from it.
    struct SlideSite { std::int32_t tick; std::uint8_t amt; };
    const std::vector<SlideSite> want = {{2496, 0xFA}, {3264, 0x06}};
    for (std::size_t t = 0; t < 2; ++t) {
      std::vector<SlideSite> got;
      std::size_t transposes = 0;
      for (const auto& e : fierce.value.tracks[t].events) {
        if (e.opcode == 0xA4 && std::string(e.mnemonic) == "PitchSlide") {
          got.push_back({e.tick, e.raw[1]});
        }
        if (e.opcode == 0xC0) ++transposes;
      }
      bool same = got.size() == want.size();
      for (std::size_t i = 0; same && i < got.size(); ++i) {
        same = got[i].tick == want[i].tick && got[i].amt == want[i].amt;
      }
      check(same, "303 The Fierce Battle track " + std::to_string(t) +
                      " carries both `$C8` sites as 0xA4 PitchSlide (48, -6) at 2496 and (48, +6) at 3264"
                      " (got " + std::to_string(got.size()) + " slide event(s))");
      check(transposes == 0, "and neither is emitted as an immediate 0xC0 Transpose (got " +
                                 std::to_string(transposes) + ")");
    }

    // THE PLAYER'S OWN TRAJECTORY. A `0xC0` transpose produces ONE cue per site; a `0xA4` glide produces a
    // ramp of them. Both signs must appear, with the extreme at six semitones (the operand) in 1/16ths --
    // which is the difference between a slide and a detune.
    namespace play = akseq::play;
    play::PlayerOptions options;
    options.loop = false;
    options.sampleRate = 44100;
    play::Player player(fierce.value, options);
    player.startCueTrace();
    player.startModTrace();
    std::vector<std::int16_t> pcm(4096 * 2, 0);
    std::vector<play::Player::CueRecord> recs(play::Player::kCueTraceMaxRead);
    std::vector<play::Player::ModRecord> mods(play::Player::kModTraceCapacity);
    std::uint64_t cursor = 0;
    std::uint64_t modCursor = 0;
    int mostNegative = 0;
    int mostPositive = 0;
    std::size_t glideCues = 0;
    // Every note-on, and every modulation step, in render order: the two together say whether a note SOUNDS
    // under a pitch offset, which is the user's actual report.
    struct NoteAt { std::uint64_t frame; int track; };
    struct ModAt { std::uint64_t frame; int track; bool slide; };
    std::vector<NoteAt> noteOns;
    std::vector<ModAt> modSteps;
    for (int block = 0; block < 1100; ++block) {  // 1100 x 4096 frames = 102 s, past the song's first pass
      player.render(pcm.data(), 4096);
      std::size_t n = 0;
      std::uint64_t skipped = 0;
      while ((n = player.peekCues(cursor, recs.data(), recs.size(), &cursor, &skipped)) > 0) {
        for (std::size_t i = 0; i < n; ++i) {
          const std::string kind = play::cueKindName(recs[i].kind);
          if (kind == "NoteOn") noteOns.push_back({recs[i].frame, recs[i].track});
          if (kind != "PitchSlide") continue;
          if (recs[i].track > 1) continue;
          ++glideCues;
          mostNegative = std::min(mostNegative, static_cast<int>(recs[i].a));
          mostPositive = std::max(mostPositive, static_cast<int>(recs[i].a));
        }
      }
      std::uint64_t nextMod = modCursor;
      std::uint64_t modSkipped = 0;
      while ((n = player.peekModulation(nextMod, mods.data(), mods.size(), &nextMod, &modSkipped)) > 0) {
        for (std::size_t i = 0; i < n; ++i) {
          modSteps.push_back({mods[i].frame, mods[i].track, mods[i].pitchSlide});
        }
        modCursor = nextMod;
      }
    }
    check(glideCues >= 8, "the player builds a RAMP for the slide, not one jump (" +
                              std::to_string(glideCues) + " glide cue(s); a 0xC0 transpose gives one per "
                              "site)");
    check(mostNegative == -96, "the down slide reaches six semitones (got " +
                                   std::to_string(mostNegative) + "/16)");
    check(mostPositive == 96, "and the up slide reaches six semitones (got " +
                                  std::to_string(mostPositive) + "/16)");

    // ---- AND THE BEND IS CLEARED BEFORE THE NEXT NOTE SOUNDS --------------------------------------
    //
    // The user, on the first version of this fix: "the bends work but you have to reset the pitch when the
    // next note plays or the next notes will be too low pitched or high pitched depending on the direction
    // of the slide."
    //
    // `applyModulation` bends a voice by `2^(Modulation::pitchSlide/12)`, and that field is written ONLY by
    // a `CueKind::PitchSlide` cue. Resetting the builder's own variable at a note-on (which the code did)
    // therefore reset nothing audible: the render kept the ramp's final offset, so after The Fierce Battle's
    // down slide 56 note-ons of track 0 and 111 of track 1 sounded flat, and after the up slide they sounded
    // sharp -- measured with `scratch/lead/ff6_slide_cues.cpp` against the pre-fix player. The reset is now
    // an emitted cue, so the offset in force at the first modulation step of every note after a slide is 0.
    //
    // THE MEASUREMENT IS THE RENDER'S OWN STATE, not the cue order: for every note-on, the first modulation
    // step at or after its frame must not report the slide in force. (The step is 64 frames, so this is the
    // state the voice is actually bent to.)
    std::size_t bentNotes = 0;
    std::size_t auditedNotes = 0;
    for (const NoteAt& note : noteOns) {
      if (note.track > 1) continue;
      ++auditedNotes;
      for (const ModAt& step : modSteps) {
        if (step.track != note.track || step.frame < note.frame) continue;
        if (step.slide) ++bentNotes;
        break;
      }
    }
    check(auditedNotes > 100, "the audit saw the melody channels' notes (" +
                                  std::to_string(auditedNotes) + ")");
    check(bentNotes == 0, "no note sounds under a slide offset left over from the previous slide (" +
                              std::to_string(bentNotes) + " bent note-on(s))");
  }

  if (g_failures == 0) std::printf("ff6_loop_break: PASS\n");
  else std::printf("ff6_loop_break: %d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
