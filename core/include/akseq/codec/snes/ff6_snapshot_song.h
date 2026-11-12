// Akao Sequencer -- WHICH FF6 ROM SONG A `.spc` SNAPSHOT HOLDS, from the title the dumper wrote.
//
// =============================================================================================
// WHY THIS EXISTS: THE FIRST-MATCH SUFFIX JOIN PUT AN FF6 SONG IN ANOTHER GAME'S LIBRARY
// =============================================================================================
//
// `snapshotSampleNames()` names a snapshot's samples from `kFf6SlotMap[song][program]`, and the song
// used to be found by matching the snapshot's ID666 title against the FF5 table FIRST, then the FF6
// table, taking the first title that matched exactly or as a suffix after a space. Both halves went
// wrong, measured over the 166 `FF6SNES/*.spc` fixtures (docs/175 WP-B, 2026-11-12):
//
//   * "Fanfare" suffix-matched the FF6 table's "999 Unused Fanfare" before its own "106 Fanfare", so
//     `106 Fanfare` got another song's rows. "Train" matched "116 The Phantom Train" by the same rule
//     -- right by accident (the extraction unions those two snapshots) and only because the loose
//     rule ignored the word "Phantom".
//   * The FF5 table is tried FIRST, and six FF5 titles are shared with FF6 songs by name:
//     "Victory's Fanfare", "The Decisive Battle", "The Fierce Battle", "The Prelude". So
//     `106 Fanfare`, `124 The Decisive Battle`, `303 The Fierce Battle` and `316 The Prelude` joined
//     the FF5 slot map and carried FF5 library names -- the wrong game's samples, not merely no
//     names.
//
// THE RULE HERE, and why each part is stated rather than implied:
//   * A SUFFIX IS NOT AN IDENTITY. The ROM table title is a CATALOGUE TOKEN plus the game's own
//     title ("316 The Prelude", "101b Opening Theme (part 2)", "999 Unused Fanfare"); strip the
//     token and compare the REMAINDER to the ID666 title EXACTLY. "Fanfare" then matches only
//     "106 Fanfare", and "Unused Fanfare" only "999 Unused Fanfare".
//   * AN AMBIGUOUS TITLE GETS NO JOIN. Missing names are a visible placeholder; another song's names
//     are a silent lie. Both an exact-title tie and a remainder tie return -1.
//   * THE UNION CAPTURES ARE NAMED EXPLICITLY. Four ROM songs were extracted from a UNION of
//     snapshots (tools/make_ff6_slot_map.py's header: `116`/`999 Train`, `999 Rumbling`/`999 Strong
//     Wind`, `314a`-`314c`, `315b`/`3.15`), and `instruments/ff6.sample_library.json`'s
//     `songKeyRule` records the same sets. Those captures' ID666 titles are the game's part titles,
//     not the union's table title, so they need this table. `999 Train`'s ID666 title is EMPTY and
//     cannot be named here at all -- it is named from its DIR's own content (see
//     `ff6_sample_content_ids_generated.h`), which is the extraction's own method (163/166
//     snapshots resolved by content).
//
// WHAT IT DOES NOT DO: it does not claim a snapshot with no usable title is anything, and it does
// not gate on the game -- the caller probes the driver first (an FF6 snapshot must never consult
// the FF5 table). This function answers only "which FF6 ordinal does this title name".
#pragma once

#include <cstddef>
#include <string_view>

#include "akseq/codec/snes/ff6_rom_songs_generated.h"

namespace akseq::codec::snes {

// ONE ID666 TITLE THE UNION KNOWLEDGE NAMES, and the ROM song ordinal it resolves to.
//
// PROVENANCE, stated rather than assumed. The union sets are the extraction's, from
// `scratch/ff6/rom_song_table.json`'s `primary`/`aliases` -- the same table
// `tools/make_ff6_slot_map.py` reads to build `kFf6SlotMap` -- and `instruments/ff6.sample_library.json`'s
// `songKeyRule` records them in prose. The ID666 spellings were MEASURED from the fixtures the union
// table's file stems name:
//   314b Dancing Mad (part 2).spc   ID666 "Dancing Mad (part 2)"   -> 314a's ordinal (52)
//   314c Dancing Mad (part 3).spc   ID666 "Dancing Mad (part 3)"   -> 314a's ordinal (52)
//   315b Ending Theme (part 2).spc  ID666 "Ending Theme (part 2)"  -> 3.15's ordinal (76)
//   3.15 - Ending theme #2 fixed for TSSF.spc  ID666 "3.15 - Ending Theme #2" (edited) -> (76)
//   999 Strong Wind.spc            ID666 "Strong Wind"            -> 999 Rumbling's ordinal (50)
//   ff6-s05.spc (999 Train alias)  ID666 "Train"                  -> 116's ordinal (29)
// `999 Train.spc` itself has an EMPTY ID666 title, so it cannot appear here; the content join names
// it. `999 Dancing Mad (Full)` / `ff6-b01` are composites of 314a-314e with no single ROM song and
// are deliberately absent.
struct Ff6SnapshotTitleAlias {
  std::string_view id666Title;
  int songIndex;  // position in `kFf6RomSongs`
};

inline constexpr Ff6SnapshotTitleAlias kFf6SnapshotTitleAliases[] = {
    {"3.15 - Ending Theme #2", 76},
    {"Ending Theme (part 2)", 76},
    {"Dancing Mad (part 2)", 52},
    {"Dancing Mad (part 3)", 52},
    {"Strong Wind", 50},
    {"Train", 29},
};

// THE ROM TABLE'S CATALOGUE TOKEN: one or more digits, an optional single lowercase part letter, then
// spaces ("316 ", "101b ", "999 "). Deliberately does NOT strip "3.15 - ..." (the digit is followed by
// a dot, not the token's space), which is why that title needs its alias above.
[[nodiscard]] constexpr std::string_view ff6SnapshotTitleRemainder(std::string_view tableTitle) noexcept {
  std::size_t at = 0;
  while (at < tableTitle.size() && tableTitle[at] >= '0' && tableTitle[at] <= '9') ++at;
  if (at == 0) return tableTitle;  // no catalogue token: the title IS the remainder
  if (at < tableTitle.size() && tableTitle[at] >= 'a' && tableTitle[at] <= 'z') ++at;
  const std::size_t beforeSpaces = at;
  while (at < tableTitle.size() && tableTitle[at] == ' ') ++at;
  if (at == beforeSpaces) return tableTitle;  // the digits were not a token (e.g. "3.15 - ...")
  return tableTitle.substr(at);
}

// THE ROM SONG ORDINAL A SNAPSHOT'S ID666 TITLE NAMES, or -1 when it names none unambiguously.
[[nodiscard]] constexpr int ff6SnapshotSongIndex(std::string_view id666Title) noexcept {
  if (id666Title.empty()) return -1;
  for (const Ff6SnapshotTitleAlias& alias : kFf6SnapshotTitleAliases) {
    if (alias.id666Title == id666Title) {
      return alias.songIndex >= 0 && static_cast<std::size_t>(alias.songIndex) < kFf6RomSongCount
                 ? alias.songIndex
                 : -1;
    }
  }
  // EXACT TABLE TITLE FIRST: a title the table carries verbatim (the pre-existing behaviour for
  // snapshots whose ID666 title already includes the catalogue token).
  int found = -1;
  std::size_t matches = 0;
  for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
    if (std::string_view(kFf6RomSongs[i].title) == id666Title) {
      found = static_cast<int>(i);
      ++matches;
    }
  }
  if (matches == 1) return found;
  if (matches > 1) return -1;  // an exact tie is not an identity
  // THEN THE UNIQUE EXACT REMAINDER (the catalogue token stripped). A suffix is not accepted: a
  // suffix that is not the whole remainder is exactly the "Unused Fanfare" mistake.
  matches = 0;
  for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
    if (ff6SnapshotTitleRemainder(std::string_view(kFf6RomSongs[i].title)) == id666Title) {
      found = static_cast<int>(i);
      ++matches;
    }
  }
  return matches == 1 ? found : -1;
}

}  // namespace akseq::codec::snes
