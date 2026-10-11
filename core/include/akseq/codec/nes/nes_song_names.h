// The FF1/FF2/FF3 SONG NAMES, indexed by the ROM's own song number.
//
// =============================================================================
// WHY THIS TABLE EXISTS, AND WHY IT IS RESEARCH RATHER THAN A LOOKUP
// =============================================================================
//
// Neither an iNES ROM nor an NSF stores a song's name: the ROM's track table holds stream addresses
// (docs/36 §2.1, docs/37 §1.1, docs/38 §1.1) and the NSF header only counts songs. So "what is song
// 7 called" is an ASSIGNMENT, and docs/41-nes-song-names.md records the evidence behind each column
// here — including the trap that decides the whole exercise: **album order is not ROM order**, so a
// soundtrack listing must never drive the ordering. Every row below is in ROM order.
//
// THE SOURCES, column by column:
//   * FF1 — docs/36 §2.1's table, decoded from the ROM's own pointer table (track id `$41`+index)
//     and named from GilGalad's preserved labels [C].
//   * FF2 — docs/37 §1.1's table, from [Q] with the addresses cross-checked (track `$00`+index).
//   * FF3 — the NSF's companion `.m3u` (nsfe2m3u, tagged by Warpstar), which is the one source that
//     states each name WITH its song number; docs/41 §3 gives the three independent facts showing
//     that numbering is the ROM's `$00`-`$40`.
//
// TITLES ARE NOT TRANSLATED. They are proper nouns, like the AKAO version strings: a translated song
// title helps nobody and would disagree with every other tool. The table is `const char*` for that
// reason, and it is deliberately not a catalogue key.
//
// THE COUNTS ARE ASSERTED against the registry (`nes_drivers.h`), so a table that drifts from the
// driver's own song count is a compile error rather than a picker with the wrong row named.

#pragma once

#include "akseq/codec/nes/nes_drivers.h"  // kNesDrivers / kNesFf3TrackCount: the counts asserted below

#include <cstddef>
#include <cstdint>

namespace akseq::codec::nes {

// FF1's 24 entries, track id `$41` + index (docs/36 §2.1). Entry 21 is the Prelude again: the ROM's
// table really does carry the duplicate, so the picker shows both rather than hiding one.
inline constexpr const char* kFf1SongNames[] = {
    "Prelude",
    "Prologue (bridge scene)",
    "Ending (epilogue)",
    "Overworld",
    "Ship",
    "Airship",
    "Town",
    "Coneria",
    "Dungeon 1",
    "Dungeon 2",
    "Dungeon 3",
    "Dungeon 4",
    "Dungeon 5",
    "Dungeon 6",
    "Shop",
    "Battle",
    "Menu",
    "Dead (game over)",
    "Fanfare",
    "Item Get 1",
    "Prelude (duplicate of 1)",
    "Treasure jingle 1",
    "Item Get 2",
    "Treasure jingle 2",
};

// FF2's 31 entries, track `$00` + index (docs/37 §1.1). Entries 4-6 are the Main Theme's three
// sharing track numbers — the ROM gives them one header between them, so they are numbered here
// rather than all bearing the same label.
inline constexpr const char* kFf2SongNames[] = {
    "Silence",
    "Prelude",
    "Sound Effect 1",
    "Chocobo Theme",
    "Main Theme",
    "Main Theme (2nd entry)",
    "Main Theme (3rd entry)",
    "Fanfare",
    "Sound Effect 2",
    "Sound Effect 3",
    "Join the Party!",
    "Castle Pandemonium",
    "Ancient Castle",
    "Tower of the Magi",
    "Imperial Army Theme",
    "Dungeon",
    "Town",
    "The Rebel Army",
    "Battle Theme",
    "Battle Theme 2",
    "Sound Effect 4",
    "Victory",
    "Game Over",
    "The Princess's Seduction",
    "Revival",
    "Reunion",
    "Escape!",
    "Waltz",
    "The Emperor's Rebirth",
    "Finale",
    "Sound Effect 5",
};

// FF3's 65 entries, song number `$00` + index (docs/41 §3). Song 41/42/51/52 and 44/48/49 are the
// multi-part "This is the Last Battle" and "The Everlasting World" groups docs/38 §1.1 describes as
// sharing channel data; 60-65 are the tail segment's sound effects plus the Crystal Room jingle.
inline constexpr const char* kFf3SongNames[] = {
    "Resting at the Inn",
    "The Prelude",
    "Crystal Cave (Into the Crystal Cave)",
    "Elia, the Maiden of Water",
    "Lute of Noah",
    "Return of the Warrior",
    "Town of Water (Town of Alm)",
    "Fanfare (Victory Fanfare)",
    "Chocobos! (Chocobo Theme)",
    "Good Ol' Fellows (Four Old Men's Theme)",
    "Go Above the Clouds! (The Enterprise Flies Through the Sky)",
    "Cute Little Tozas (Village of Little People, Tozas)",
    "Jinn, the Fire (Jinn's Curse)",
    "Living Forest",
    "Hazardous Short Music 3",
    "Beneath the Horizon (Undersea Shrine)",
    "Time Remains (Village of the Ancients)",
    "Vegies of Geasal (Geasal's Vegetables)",
    "In the Covert Town (Hidden Village of Falgabard)",
    "The Requiem (Requiem)",
    "Opening Theme",
    "Deep Under the Water (Submarine Nautilus)",
    "Shrine of Nept",
    "Item Get",
    "Garuda Defeat",
    "Big Chocobo! (Fat Chocobo Discovered)",
    "Swift Twist",
    "Good Morning! (Une's Morning Exercise)",
    "Dancer's Dance",
    "The Dungeon (Dungeon)",
    "Eternal Wind",
    "My Home Town (Hometown of Ur)",
    "Battle 1",
    "The Way to the Top (The Road to the Mountain Top)",
    "Sailing Enterprise (The Enterprise Goes Out to the Sea)",
    "The Invincible (Giant Battleship Invincible)",
    "Tower of Owen",
    "The Crystal Tower",
    "Let Me Know the Truth (House of Doga and Une)",
    "Forbidden Land (Forbidden Land Eureka)",
    "This is the Last Battle (Last Battle) -3-",
    "The Dark Crystals",
    "Battle 2",
    "The Everlasting World (Ending Theme) -2-",
    "Castle of Hain",
    "Chocobo Forest",
    "Let's Play the Piano Again! (Piano Practice 2)",
    "The Everlasting World (Ending Theme) -3-",
    "The Everlasting World (Ending Theme) -1-",
    "Hazardous Short Music 1",
    "This is the Last Battle (Last Battle) -1-",
    "This is the Last Battle (Last Battle) -2-",
    "Let's Play the Piano! (Piano Practice 1)",
    "Parting with a Companion",
    "Added Companion",
    "Hazardous Short Music 2",
    "Salonia (Megalopolis of Salonia)",
    "The Boundless Ocean",
    "Fall (sound effect)",
    "Danger (sound effect)",
    "Shattering (sound effect)",
    "Applause (sound effect)",
    "Boo (sound effect)",
    "Bahamut Flies About (sound effect)",
    "Crystal Room",
};

// A song's name, or nullptr when the game's table does not reach that number. Song numbers are the
// ROM's own, 0-based: the same number `decodeNesRomSong(rom, song)` takes.
[[nodiscard]] constexpr const char* nesSongName(NesGame game, int song) noexcept {
  if (song < 0) return nullptr;
  switch (game) {
    case NesGame::Ff1:
      return static_cast<std::size_t>(song) < (sizeof(kFf1SongNames) / sizeof(kFf1SongNames[0]))
                 ? kFf1SongNames[song]
                 : nullptr;
    case NesGame::Ff2:
      return static_cast<std::size_t>(song) < (sizeof(kFf2SongNames) / sizeof(kFf2SongNames[0]))
                 ? kFf2SongNames[song]
                 : nullptr;
    case NesGame::Ff3:
      return static_cast<std::size_t>(song) < (sizeof(kFf3SongNames) / sizeof(kFf3SongNames[0]))
                 ? kFf3SongNames[song]
                 : nullptr;
    case NesGame::Unknown: break;
  }
  return nullptr;
}

// The tables must name every song the drivers can decode — a drift here would leave a picker row
// unnamed without saying so, which is the kind of silence this project pays for.
static_assert(sizeof(kFf1SongNames) / sizeof(kFf1SongNames[0]) == 24,
              "FF1's name table must cover its 24-entry ROM table");
static_assert(sizeof(kFf2SongNames) / sizeof(kFf2SongNames[0]) == 31,
              "FF2's name table must cover its 31-entry table");
static_assert(sizeof(kFf3SongNames) / sizeof(kFf3SongNames[0]) == kNesFf3TrackCount,
              "FF3's name table must cover all 65 tracks");
static_assert(nesSongName(NesGame::Ff1, 0) != nullptr && nesSongName(NesGame::Ff1, 23) != nullptr,
              "FF1's first and last songs must resolve");
static_assert(nesSongName(NesGame::Ff1, 24) == nullptr, "a song past the table resolves to null");
static_assert(nesSongName(NesGame::Ff3, 64) != nullptr, "FF3's last song must resolve");

}  // namespace akseq::codec::nes
