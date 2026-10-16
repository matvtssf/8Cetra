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
  std::size_t notesFlagged = 0;
  std::size_t suppressible = 0;
};

// Walk one converted track exactly as the model reads it: `0xCC` opens a window, `0xCD` closes it, and the
// span rule is the driver's two-tick cut applied only when neither `0xCC` nor `0xD0` is in force.
void walkTrack(const akao::Track& track, Totals& t) {
  bool open = false;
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
    if (open) {
      if (e.duration != written) ++t.cutInside;
    } else if (e.duration != cut) {
      ++t.uncutOutside;
    }
  }
  if (open) ++t.unclosed;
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
  std::size_t longestSerpent = 0;
  std::size_t serpentWindows = 0;
  for (std::size_t index = 0; index < snes::kFf6RomSongCount; ++index) {
    const auto seq = snes::decodeFf6RomSongToFf7(rom, index);
    if (!seq.ok()) continue;
    for (const auto& track : seq.value.tracks) {
      walkTrack(track, total);
      if (index == 65) {  // "119 The Serpent Trench": the continuous slur the Mesen watch measured
        std::size_t run = 0;
        bool open = false;
        for (const auto& e : track.events) {
          if (e.opcode == 0xCC) {
            ++serpentWindows;
            run = 0;
            open = true;
            continue;
          }
          if (e.opcode == 0xCD) {
            longestSerpent = std::max(longestSerpent, run);
            open = false;
            continue;
          }
          if (open && e.category == akao::Category::Note) ++run;
        }
        if (open) longestSerpent = std::max(longestSerpent, run);
      }
    }
    const auto source = snes::decodeFf6RomSong(rom, snes::kFf6RomSongs[index]);
    if (!source.ok()) continue;
    for (const auto& track : source.value.tracks) {
      for (const auto& note : track.notes) {
        if (note.cls != snes::Ff6NoteClass::Note) continue;
        if (note.slur || note.legato) ++total.notesFlagged;
        if (note.keyOnSuppressed) ++total.suppressible;
      }
    }
  }

  std::printf("slur_windows: %zu window(s), %zu note(s) inside, %zu flagged by the source\n", total.windows,
              total.notesInside, total.notesFlagged);
  std::printf("  rests inside a window %zu (must be 0), ties inside %zu, notes whose attack the one-shot "
              "gate suppressed %zu\n",
              total.restsInside, total.tiesInside, total.suppressible);

  check(total.restsInside == 0,
        "a REST falls inside a 0xCC..0xCD window: the driver clears both flags at the rest, so the run must "
        "end BEFORE it (this is the check the pre-fix tree fails 1677 times)");
  check(total.doubleOn == 0, "a 0xCC was emitted while a window was already open");
  check(total.strayOff == 0, "a 0xCD was emitted with no open window");
  check(total.unclosed == 0, "a window was left open at the end of a track");
  check(total.notesInside == total.notesFlagged,
        "the notes inside windows do not equal the notes the decoder flagged (" +
            std::to_string(total.notesInside) + " vs " + std::to_string(total.notesFlagged) + ")");
  check(total.cutInside == 0,
        "an event inside a window was cut by two ticks: `akao_seq.cpp` applies the cut only when neither "
        "slur nor legato is in force");
  check(total.uncutOutside == 0, "an event outside every window kept its full span and should have been cut");
  check(longestSerpent >= 300,
        "119 The Serpent Trench lost its continuous slur: longest window is " +
            std::to_string(longestSerpent) + " notes, and the Mesen watch of the cartridge measured that run "
            "as continuous (~23 KON writes against ~650 pitch jumps)");
  check(serpentWindows == 2, "119 The Serpent Trench should carry one window per slurred track, found " +
                                 std::to_string(serpentWindows));

  if (failures == 0) {
    std::printf("slur_windows: PASS\n");
    return 0;
  }
  std::printf("slur_windows: %d check(s) FAILED\n", failures);
  return 1;
}
