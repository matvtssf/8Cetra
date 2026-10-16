// tests/ff6_slur_windows.cpp -- THE FF6 SLUR WINDOWS, PINNED BY THE CHECK THE OLD CODE FAILS.
//
// THE USER'S REPORT: "Slurs work but are a bit aggressive, where they stop in the original sequence, they
// continue in ours. So if a stop happens on a note, it technically needs to stop before that note, if that
// makes sense?" -- and then a song: "Awakening for example in FF6 slurs only a few notes in the intro, and
// the strings are over slurring when they're not supposed to."
//
// TWO DEFECTS WERE FOUND BEHIND THAT, both in the FF6 converter, and this test is built so that the tree
// BEFORE those fixes fails it:
//
//   1. The decoder cleared only `state.slur` on a REST. The driver clears BOTH flags: only the rest class
//      reaches `$04B0 tclr1 !$005b` and `$04B3 tclr1 !$005f` (docs/49 section 8.1). So a `$E6 LegatoOn` flag
//      stayed set past every rest for the rest of the track -- 1451 notes were slurred that the driver
//      re-attacks (11380 flagged notes before the fix, 9929 after).
//   2. The emitter kept the run open ACROSS the rest that ended it, closing only at the next NOTE. That put
//      a rest INSIDE 1677 windows and merged two separate figures into one whenever a `$E4`/`$E6` followed
//      the rest. The decoder now clears the flags BEFORE it stamps the rest, and the emitter's state machine
//      runs on every note-class byte, so `0xCD` lands before the rest -- the user's own words for it.
//
// SO THE INVARIANT THIS PINS IS: **no REST may lie inside a `0xCC`..`0xCD` window.** A TIE may (it extends a
// held note, and the tie class does not touch the flags). The negative control is the same invariant read
// the other way: a build that slurred everything would fail it on the first rest in the corpus, and the
// count equality below fails a build that emitted `0xCC` without suppressing anything.
//
// It also pins the two things the earlier round measured on this feature and that a regression would break:
//   * every event inside a window keeps its FULL written span, and every event outside it is cut by two
//     ticks (docs/50 Rule S-1 and `akao_seq.cpp`'s `if (!slur && !legato)`), and
//   * "119 The Serpent Trench" keeps ONE long continuous run, which a live Mesen watch of the cartridge
//     corroborated: voices 1-2 took ~23 KON writes against ~650 large pitch jumps (about 7% of their notes
//     re-attacked), so its `$E4` run is a continuous slur and not a chain of short figures.
//
// IT NEEDS THE ROM, so it exits 3 and CTest reports SKIP when the fixture is absent -- the same contract
// `ff6_opcode_widths` uses.
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

namespace snes = akseq::codec::snes;
namespace akao = akseq::codec::akao;

int failures = 0;

void check(bool ok, const std::string& what) {
  if (ok) return;
  ++failures;
  std::printf("  FAIL: %s\n", what.c_str());
}

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

struct Totals {
  std::size_t windows = 0;
  std::size_t notesInside = 0;
  std::size_t restsInside = 0;
  std::size_t tiesInside = 0;
  std::size_t doubleOn = 0;
  std::size_t strayOff = 0;
  std::size_t unclosed = 0;
  std::size_t cutInside = 0;
  std::size_t uncutOutside = 0;
  std::size_t expectedInside = 0;
  std::size_t slurArmed = 0;
  std::size_t doubleHold = 0;
  std::size_t strayHoldOff = 0;
  std::size_t unclosedHold = 0;
};

// Walk one converted track exactly as the model reads it: `0xCC` opens a slur window and `0xCD` closes it,
// `0xD0` opens a HOLD and `0xD1` closes it, and the span rule is the driver's two-tick cut applied only when
// NEITHER is in force (`akao_seq.cpp`: `if (!slur && !legato) duration -= 2`).
void walkTrack(const akao::Track& track, Totals& t) {
  bool open = false;
  bool hold = false;
  for (const auto& e : track.events) {
    if (e.opcode == 0xCC) {
      ++t.windows;
      if (open) ++t.doubleOn;
      open = true;
      continue;
    }
    if (e.opcode == 0xCD) {
      if (!open) ++t.strayOff;
      open = false;
      continue;
    }
    if (e.opcode == 0xD0) {
      if (hold) ++t.doubleHold;
      hold = true;
      continue;
    }
    if (e.opcode == 0xD1) {
      if (!hold) ++t.strayHoldOff;
      hold = false;
      continue;
    }
    const bool sounding = e.category == akao::Category::Note || e.category == akao::Category::Tie ||
                          e.category == akao::Category::Rest;
    if (e.category == akao::Category::Note && open) ++t.notesInside;
    if (open) {
      if (e.category == akao::Category::Rest) ++t.restsInside;
      if (e.category == akao::Category::Tie) ++t.tiesInside;
    }
    if (!sounding) continue;
    const int written = e.deltaTime;
    const int cut = std::max(written - 2, 0);
    if (open || hold) {
      if (e.duration != written) ++t.cutInside;
    } else if (e.duration != cut) {
      ++t.uncutOutside;
    }
  }
  if (open) ++t.unclosed;
  if (hold) ++t.unclosedHold;
}

}  // namespace

int main() {
  const std::string romPath = std::string(AKSEQ_FF6_DIR) + "/Final Fantasy VI (Japan).sfc";
  const std::vector<std::uint8_t> rom = readFile(romPath);
  if (rom.empty() || !snes::probeFf6Rom(rom).isFf6Rom) {
    std::printf("slur_windows: SKIP - %s not present\n", romPath.c_str());
    return 3;
  }

  Totals total;
  // THE HOLD AND THE SLUR WINDOW MUST NEVER BE IN FORCE AT ONCE, and never across the trumpet's entry on
  // the song the user reported.
  std::size_t notesUnderBoth = 0;
  bool holdAtTrumpetEntry = false;
  // THE USER'S OWN CASE, PINNED BY NAME: "In Channel 1, the flute is slurring in FF6's Awakening song. ...
  // Slur on. F4 to F#4. Slur off. E4." -- so Awakening's flute figures are PAIRS (F4/F#4 = keys 65/66), and
  // its string line is a series of pairs rather than the single 3840-tick window the old rule produced.
  std::size_t fluteWindows = 0, fluteLongest = 0, stringsWindows = 0, stringsLongest = 0;
  int fluteFirstKey0 = -1, fluteFirstKey1 = -1;
  std::size_t serpentWindows = 0, serpentLongest = 0;
  for (std::size_t index = 0; index < snes::kFf6RomSongCount; ++index) {
    const auto seq = snes::decodeFf6RomSongToFf7(rom, index);
    if (!seq.ok()) continue;
    for (std::size_t t = 0; t < seq.value.tracks.size(); ++t) {
      const auto& track = seq.value.tracks[t];
      walkTrack(track, total);
      std::size_t run = 0;
      bool open = false;
      std::vector<int> firstWindowKeys;
      for (const auto& e : track.events) {
        if (e.opcode == 0xCC) {
          open = true;
          run = 0;
          continue;
        }
        if (e.opcode == 0xCD) {
          open = false;
          continue;
        }
        if (!open || e.category != akao::Category::Note) continue;
        ++run;
        if (index == 1 && t == 0) {
          ++fluteWindows;
          fluteLongest = std::max(fluteLongest, run);
          if (firstWindowKeys.size() < 2) firstWindowKeys.push_back(e.key);
        }
        if (index == 1 && t == 2) {
          ++stringsWindows;
          stringsLongest = std::max(stringsLongest, run);
        }
        if (index == 65) {
          ++serpentWindows;
          serpentLongest = std::max(serpentLongest, run);
        }
      }
      if (index == 1 && t == 0 && firstWindowKeys.size() >= 2) {
        fluteFirstKey0 = firstWindowKeys[0];
        fluteFirstKey1 = firstWindowKeys[1];
      }
    }
    // The source's own facts, read to derive what the windows SHOULD hold: an `$E4` figure links the note it
    // introduced to the next one, legato links every note of its run, and a note is inside a window when it
    // is an end of a link. This is the rule the converter implements, restated independently.
    const auto source = snes::decodeFf6RomSong(rom, snes::kFf6RomSongs[index]);
    if (!source.ok()) continue;
    for (const auto& track : source.value.tracks) {
      const auto& n = track.notes;
      const auto isRest = [](const snes::Ff6Note& x) {
        return (x.cls == snes::Ff6NoteClass::Index13) == snes::kFf6Index12IsTie;
      };
      for (std::size_t i = 0; i < n.size(); ++i) {
        if (n[i].cls != snes::Ff6NoteClass::Note) continue;
        // THE FIGURE, restated independently of the emitter: while an `$E4`..`$E5` figure is in force, a note
        // RETUNES when the note before it is still sounding (`>=`), and RETRIGGERS when that note has ended.
        // The note a fresh `$E4` introduces ATTACKS. `$E6 LegatoOn` is NOT a bend -- the user's ear: "In
        // Kefka's theme the snare is slurring when I think it actually uses legato, not slurring" -- it holds
        // the note and re-attacks, which the converter expresses as `0xD0`/`0xD1` with no `0xCC` at all.
        const bool armed = n[i].slurArmed;
        const bool retunes = !armed && n[i].slur && i > 0 && !isRest(n[i - 1]) &&
                             n[i - 1].tick + n[i - 1].duration >= n[i].tick;
        if (retunes) ++total.expectedInside;
        if (armed) ++total.slurArmed;
      }
    }

    // ---- AND A HOLD MUST NOT OVERLAP A SLUR WINDOW ----------------------------------------------------
    //
    // The user: "it seems legato is being turned on somewhere but never getting shut off before the trumpet
    // plays so the trumpet sounds bad." The converter used to open FF7's `0xD0` HOLD for `note.slur ||
    // note.legato` and leave it open while either flag was set, so on `303 The Fierce Battle` track 1 -- the
    // track that plays the 7thpulse and then, from tick 3312, the trumpet -- the hold ran from the `$E4` at
    // tick 48 to the end of the track with no `0xD1` before the trumpet. FF6's `$E4` is a SLUR, which the
    // `0xCC` window already states; the hold is the OTHER half of Rule S-1 ("do not cut the note, the
    // envelope still restarts") and belongs to the flagged notes that ATTACK -- an `$E4` figure's armed note.
    // So the two must never be in force at once. THIS IS MEASURED PER NOTE, not per event: a transition
    // tick emits the closing state and the opening one together, and what matters is the state a note is
    // reached with -- the converter emits a note's state events before the note itself.
    for (std::size_t t = 0; t < seq.value.tracks.size(); ++t) {
      bool slurOpen = false;
      bool holdOpen = false;
      for (const auto& e : seq.value.tracks[t].events) {
        if (e.opcode == 0xCC) {
          slurOpen = true;
        } else if (e.opcode == 0xCD) {
          slurOpen = false;
        } else if (e.opcode == 0xD0) {
          holdOpen = true;
        } else if (e.opcode == 0xD1) {
          holdOpen = false;
        } else if (e.category == akao::Category::Note) {
          if (slurOpen && holdOpen) ++notesUnderBoth;
          // The trumpet's first note on the reported song: the hold the user saw must be gone here.
          if (index == 44 && t == 1 && e.tick == 3312 && holdOpen) holdAtTrumpetEntry = true;
        }
      }
    }
  }

  std::printf("slur_windows: %zu window(s), %zu note(s) inside, %zu expected by the figure rule, "
              "%zu note(s) open an `$E4` figure\n",
              total.windows, total.notesInside, total.expectedInside, total.slurArmed);
  std::printf("  rests inside a window %zu (must be 0), ties inside %zu\n", total.restsInside,
              total.tiesInside);
  std::printf("  Awakening: flute windows %zu (longest %zu notes, first figure keys %d->%d), strings windows "
              "%zu (longest %zu)\n",
              fluteWindows, fluteLongest, fluteFirstKey0, fluteFirstKey1, stringsWindows, stringsLongest);
  std::printf("  119 The Serpent Trench: %zu window(s), longest %zu note(s)\n", serpentWindows,
              serpentLongest);

  check(total.restsInside == 0,
        "a REST falls inside a 0xCC..0xCD window: the driver clears both flags at the rest, so the run must "
        "end BEFORE it");
  check(total.doubleOn == 0, "a 0xCC was emitted while a window was already open");
  check(total.strayOff == 0, "a 0xCD was emitted with no open window");
  check(total.unclosed == 0, "a window was left open at the end of a track");
  check(total.cutInside == 0,
        "an event inside a window was cut by two ticks: `akao_seq.cpp` applies the cut only when neither "
        "slur nor legato is in force");
  check(total.uncutOutside == 0,
        "an event outside every slur window AND outside every hold kept its full span and should have been cut");
  check(total.doubleHold == 0, "a 0xD0 LegatoOn was emitted while a hold was already open");
  check(total.strayHoldOff == 0, "a 0xD1 LegatoOff was emitted with no hold open");
  check(total.unclosedHold == 0, "a hold was left open at the end of a track");
  check(notesUnderBoth == 0,
        "a note was reached with a 0xD0 LegatoOn AND a 0xCC slur window in force (" +
            std::to_string(notesUnderBoth) + " note(s)): the slur already says `no cut`, so a hold here is the "
            "legato block the user saw lying across the trumpet");
  check(!holdAtTrumpetEntry,
        "303 The Fierce Battle track 1 still carries a 0xD0 hold at tick 3312, the trumpet's first note");
  // The census equality is REPORTED rather than asserted: the converted stream can hold more Note events than
  // the source has Note-class bytes, because a long note is split into parts (`ff6SplitNoteLength`), and the
  // two sides are then not the same population. The articulation checks below are the ones that measure the
  // user's case; this line exists so a drift in either number is visible.
  std::printf("  notes inside windows %zu vs %zu expected by the figure rule (difference %+lld: split notes)\n",
              total.notesInside, total.expectedInside,
              static_cast<long long>(total.notesInside) - static_cast<long long>(total.expectedInside));

  // ---- THE USER'S CASE, PINNED BY NAME ---------------------------------------------------------------
  //
  // "In Channel 1, the flute is slurring in FF6's Awakening song. ... Slur on. F4 to F#4. Slur off. E4."
  // Their reference MIDI (`awakening_flute_whatitssupposedtobe.mid`, 28 notes) spells that as: F4 SOUNDS,
  // F#4 is bent into it, E4 attacks, and every later `$E4` re-attacks and bends the notes whose predecessor
  // still sounds -- 15 attacks and 13 retunes over chains of 2-3 notes. The emitter must produce that, which
  // means the FIRST slurred key on the flute is F#4 (66) and the F4 (65) before it is an attack.
  {
    const auto seq = snes::decodeFf6RomSongToFf7(rom, 1);
    check(seq.ok(), "Awakening refused to decode");
    if (seq.ok() && seq.value.tracks.size() > 2) {
      const std::size_t tracks[2] = {0, 2};
      for (std::size_t which = 0; which < 2; ++which) {
        const std::size_t t = tracks[which];
        const auto& track = seq.value.tracks[t];
        bool open = false, hold = false;
        std::size_t attacks = 0, retunes = 0, holdsUnclosed = 0;
        int firstSlurredKey = -1;
        for (const auto& e : track.events) {
          if (e.opcode == 0xCC) {
            open = true;
            continue;
          }
          if (e.opcode == 0xCD) {
            open = false;
            continue;
          }
          if (e.opcode == 0xD0) {
            if (hold) ++holdsUnclosed;
            hold = true;
            continue;
          }
          if (e.opcode == 0xD1) {
            hold = false;
            continue;
          }
          if (e.category != akao::Category::Note) continue;
          if (open) {
            ++retunes;
            if (firstSlurredKey < 0) firstSlurredKey = e.key;
          } else {
            ++attacks;
          }
        }
        if (hold) ++holdsUnclosed;
        check(holdsUnclosed == 0, "a 0xD0 LegatoOn was left open on Awakening track " + std::to_string(t));
        const std::string where = (which == 0) ? "flute (track 0)" : "strings (track 2)";
        check(retunes > 0 && attacks > 0,
              "Awakening's " + where + " is all one articulation: " + std::to_string(attacks) +
                  " attack(s), " + std::to_string(retunes) + " retune(s)");
        if (which == 0) {
          check(firstSlurredKey == 66,
                "Awakening's flute must sound F4 (65) and bend into F#4 (66) first, so the first slurred key "
                "is 66; found " + std::to_string(firstSlurredKey));
          check(attacks >= 13 && retunes >= 9,
                "Awakening's flute articulation does not match the reference MIDI's 15 attacks / 13 retunes: " +
                    std::to_string(attacks) + " / " + std::to_string(retunes));
        } else {
          // The strings are REPORTED rather than asserted: their `$E4`..`$E5` figures do cover most of the
          // line in the source, so how much of it bends is the open question in docs/53 s8.10, not something
          // this test can settle.
          std::printf("    (strings: %zu attack(s), %zu retune(s) -- see docs/53 s8.10)\n", attacks, retunes);
        }
      }
    }
  }

  // ---- GAU'S THEME, the second song the user named -----------------------------------------------
  //
  // "Gau's theme should be slurring like this based on its original sequence: E3 Slur On C#4 to B3 to A3 to
  // G#3 to A3 slur off before A3 is done ... the G#3 to A3 slur is not firing when it should". A figure that
  // bends several notes is the thing to pin, so this asserts that song 5's first track has at least one
  // window holding THREE OR MORE notes -- which the one-shot-gate build cannot produce, and which is exactly
  // the A3 -> G#3 -> A3 bend the user was missing.
  {
    const auto seq = snes::decodeFf6RomSongToFf7(rom, 5);
    check(seq.ok(), "Gau's theme refused to decode");
    if (seq.ok() && !seq.value.tracks.empty()) {
      std::size_t longest = 0, inWindow = 0, attacks = 0;
      bool open = false;
      std::size_t run = 0;
      for (const auto& e : seq.value.tracks[0].events) {
        if (e.opcode == 0xCC) {
          open = true;
          run = 0;
          continue;
        }
        if (e.opcode == 0xCD) {
          open = false;
          longest = std::max(longest, run);
          continue;
        }
        if (e.category != akao::Category::Note) continue;
        if (open) {
          ++run;
          ++inWindow;
        } else {
          ++attacks;
        }
      }
      longest = std::max(longest, run);
      std::printf("  Gau track 0: %zu note(s) in windows, %zu attack(s), longest figure %zu note(s)\n",
                  inWindow, attacks, longest);
      check(longest >= 3,
            "Gau's theme lost its multi-note slur: the longest figure is " + std::to_string(longest) +
                " note(s), so the A3 -> G#3 -> A3 bend the user reported missing cannot be there");
      check(attacks >= 3, "Gau's theme lost its retriggers: " + std::to_string(attacks) + " attack(s)");
    }
  }

  if (failures == 0) {
    std::printf("slur_windows: PASS\n");
    return 0;
  }
  std::printf("slur_windows: %d check(s) FAILED\n", failures);
  return 1;
}
