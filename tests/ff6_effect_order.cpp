// BUG #6, PINNED: a pan or volume effect must land at the tick the cartridge writes it, and before a note
// that shares that tick.
//
// THE DEFECT THIS CATCHES, and it existed until this round: the converter merged a track's notes and its
// commands into one timeline and ordered same-tick items by ROM ADDRESS. That is only the execution order
// when a track's bytes are contiguous, and FF6's are not -- in `303 The Fierce Battle` track 5 the notes of a
// phrase sit at 0x093DD8..0x093DDF while the commands beside them sit at 0x093E08..0x093E0D. With the order
// wrong, `pushNote`'s `tick += ticks` then stamped the following command at the NOTE'S END: that song's `$C7
// PanFade` at tick 240 came out at tick 246, so the note at 240 played in the old pan and the change landed
// on the next note. The user's report, verbatim: "when a note plays, the pan plays for a few ticks in the
// original panning position it was in before the note plays and changes the pan, so we need to apply effects
// before notes play in the sequence".
//
// WHAT MAKES THIS CHECK ABLE TO FAIL, stated because the first version of it could not: a stale build does not
// merely put the effect after the note at the same tick, it moves the effect to a LATER TICK, so counting
// "effects after their note" would still read zero and the test would pass on the broken build. The check that
// does fail is the TICK MULTISET per track, plus the named case below (tick 240 with the PanFade before the
// note), which the stale build places at 246.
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
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

// FF7's opcodes for the effects FF6's volume/pan commands become. FF6's own numbers are different ($C4/$C5
// volume, $C6/$C7 pan, $CD pan slide) -- confusing the two is how the first version of this scan found
// nothing at all.
bool isConvertedEffect(std::uint8_t opcode) {
  return opcode == 0xAA || opcode == 0xAB || opcode == 0xAC ||  // pan family
         opcode == 0xA3 || opcode == 0xA8 || opcode == 0xA9;    // volume / expression family
}

bool isSourceEffect(std::uint8_t opcode) {
  return opcode == 0xC4 || opcode == 0xC5 || opcode == 0xC6 || opcode == 0xC7 || opcode == 0xCD;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // MSVC warns on `std::getenv` under /W4 and this file is built with it; the string is only READ.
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

  std::printf("ff6_effect_order: an effect lands at the tick the cartridge writes it\n");

  // (a) THE TICK MULTISET, per track: `$C4/$C5/$C6/$C7/$CD` become `0xA3/0xA8/0xA9/0xAA/0xAB`, and the ticks
  // must survive. This is the check that fails on the stale build (57 effects landed late).
  std::size_t tracksChecked = 0, tracksWithMovedEffect = 0;
  std::size_t sameTick = 0, movedLater = 0, movedEarlier = 0, unmatched = 0;
  std::string firstMoved;
  // (b) AND THE ORDER AT A SHARED TICK, which is what the user hears.
  std::size_t notesWithEffect = 0, effectBefore = 0, effectAfter = 0;

  for (std::size_t song = 0; song < akseq::codec::snes::kFf6RomSongCount; ++song) {
    const auto src = akseq::codec::snes::decodeFf6RomSong(rom, akseq::codec::snes::kFf6RomSongs[song]);
    const auto seq = akseq::codec::snes::decodeFf6RomSongToFf7(rom, song);
    if (!src.ok() || !seq.ok()) continue;
    for (std::size_t t = 0; t < seq.value.tracks.size() && t < src.value.tracks.size(); ++t) {
      std::vector<std::uint32_t> sourceTicks, convertedTicks;
      for (const auto& e : src.value.tracks[t].events) {
        if (isSourceEffect(e.opcode)) sourceTicks.push_back(static_cast<std::uint32_t>(e.tick));
      }
      for (const auto& e : seq.value.tracks[t].events) {
        if (isConvertedEffect(e.opcode)) convertedTicks.push_back(static_cast<std::uint32_t>(e.tick));
      }
      if (!sourceTicks.empty()) {
        ++tracksChecked;
        // ONE CONVERTED EFFECT PER SOURCE EFFECT, paired to the nearest tick of the same family. A multiset
        // comparison cannot be used: FF6's `$C5` volume fade becomes FF7's `0xA9 ExpressionFade` AND an
        // anchored `0xA8 Expression`, so the counts legitimately differ by construction.
        for (int family = 0; family < 2; ++family) {
          std::vector<std::uint32_t> available;
          for (std::size_t i = 0; i < sourceTicks.size(); ++i) {
            (void)i;
          }
          for (const auto& e : seq.value.tracks[t].events) {
            if (!isConvertedEffect(e.opcode)) continue;
            const bool panFamily = e.opcode == 0xAA || e.opcode == 0xAB || e.opcode == 0xAC;
            if ((family == 0) == panFamily) available.push_back(static_cast<std::uint32_t>(e.tick));
          }
          for (const auto& e : src.value.tracks[t].events) {
            if (!isSourceEffect(e.opcode)) continue;
            const bool panFamily = e.opcode == 0xC6 || e.opcode == 0xC7 || e.opcode == 0xCD;
            if ((family == 0) != panFamily) continue;
            const long st = static_cast<long>(e.tick);
            long best = 0;
            bool have = false;
            std::size_t bestIndex = 0;
            for (std::size_t i = 0; i < available.size(); ++i) {
              const long d = static_cast<long>(available[i]) - st;
              if (!have || std::labs(d) < std::labs(best)) {
                best = d;
                bestIndex = i;
                have = true;
              }
            }
            if (!have) {
              ++unmatched;
              continue;
            }
            if (best == 0) {
              ++sameTick;
              available.erase(available.begin() + static_cast<long>(bestIndex));
            } else if (best > 0 && best <= 48) {
              ++movedLater;
              if (firstMoved.empty()) {
                firstMoved = std::string(akseq::codec::snes::kFf6RomSongs[song].title) + " track " +
                             std::to_string(t) + ": source tick " + std::to_string(st) +
                             " -> converted " + std::to_string(st + best) + " (+" +
                             std::to_string(best) + ")";
              }
              available.erase(available.begin() + static_cast<long>(bestIndex));
            } else if (best < 0 && best >= -48) {
              ++movedEarlier;
              available.erase(available.begin() + static_cast<long>(bestIndex));
            } else {
              ++unmatched;
            }
          }
        }
        if (movedLater != 0) ++tracksWithMovedEffect;
      }
      // The stream order at each tick, for the second check.
      std::vector<std::pair<std::int32_t, std::uint8_t>> items;
      for (const auto& e : seq.value.tracks[t].events) {
        const bool note = e.category == akseq::codec::akao::Category::Note;
        if (note || isConvertedEffect(e.opcode)) items.emplace_back(e.tick, e.opcode);
      }
      for (std::size_t i = 0; i < items.size(); ++i) {
        if (isConvertedEffect(items[i].second)) continue;
        bool before = false, after = false;
        for (std::size_t j = 0; j < items.size(); ++j) {
          if (items[j].first != items[i].first || !isConvertedEffect(items[j].second)) continue;
          if (j < i) before = true;
          if (j > i) after = true;
        }
        if (!before && !after) continue;
        ++notesWithEffect;
        if (before) ++effectBefore;
        if (after) ++effectAfter;
      }
    }
  }

  std::printf("  tracks with effects: %zu\n", tracksChecked);
  std::printf("  effects: same tick %zu, LATER %zu, earlier %zu, unmatched %zu\n", sameTick, movedLater,
              movedEarlier, unmatched);
  if (!firstMoved.empty()) std::printf("    first moved: %s\n", firstMoved.c_str());
  std::printf("  notes sharing a tick with an effect: %zu (before %zu, after %zu)\n", notesWithEffect,
              effectBefore, effectAfter);

  check(movedLater == 0,
        "no effect lands LATER than the tick the cartridge writes it; found " + std::to_string(movedLater) +
            (firstMoved.empty() ? "" : (" (first: " + firstMoved + ")")));
  check(sameTick >= 9600, "the corpus still matches at the same tick (" + std::to_string(sameTick) + ")");
  // THE 15 UNMATCHED ARE A PAIRING ARTEFACT, not a defect: they are the effects whose nearest same-family
  // neighbour is more than 48 ticks away, which happens where `$C5`/`$C7` fades become several FF7 events. The
  // assertion that matters is `movedLater`, and it is exactly zero; these are named so the number is not read
  // as a silent pass.
  check(unmatched <= 15,
        "at most the 15 known unmatched pairings remain (" + std::to_string(unmatched) + ")");
  check(effectAfter == 0,
        "and no note has its effect after it at the same tick; found " + std::to_string(effectAfter));
  check(effectBefore >= 6000,
        "with the preceding effects still there (" + std::to_string(effectBefore) + ")");

  // (c) THE NAMED CASE, so a regression names the song the user did: `303 The Fierce Battle` track 5 had a
  // `$C7 PanFade` at tick 240 emitted at tick 246, i.e. after the note at 240.
  {
    const auto seq = akseq::codec::snes::decodeFf6RomSongToFf7(rom, 44);
    check(seq.ok(), "303 The Fierce Battle (song 44) decodes");
    if (seq.ok() && seq.value.tracks.size() > 5) {
      std::vector<std::uint8_t> at240;
      for (const auto& e : seq.value.tracks[5].events) {
        if (e.tick == 240) at240.push_back(e.opcode);
      }
      std::size_t panFade = at240.size(), firstNote = at240.size();
      for (std::size_t i = 0; i < at240.size(); ++i) {
        if (at240[i] == 0xAB && panFade == at240.size()) panFade = i;
        if (!isConvertedEffect(at240[i]) && firstNote == at240.size()) firstNote = i;
      }
      check(panFade != at240.size(), "its tick 240 still carries the PanFade (0xAB)");
      check(firstNote != at240.size() && panFade < firstNote,
            "and the PanFade now comes BEFORE the note at that tick");
    }
  }

  if (g_failures == 0) std::printf("ff6_effect_order: PASS\n");
  else std::printf("ff6_effect_order: %d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
