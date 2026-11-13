// GENERATED FILE -- do not edit by hand. Regenerate with
// GENERATED-PROVENANCE generator-sha256=184b0bfd23dd91e9ef0ee27c665f8338424c1226ac6660af457cc03dfb1449dd generators=tools/make_ct_rom_slot_map.py
//     python tools/make_ct_rom_slot_map.py
// (fixtures gitignored: CTSNES/Chrono Trigger (USA).sfc and the 92 CTSNES/*.spc snapshots; the evidence
// is in scratch/ct/ct_slot_map_report.txt).
//
// WHERE THESE TITLES COME FROM. The ROM's V4 song headers carry no names. A title here is the ID666
// title (bytes 0x2E..0x4D of the .spc container, NUL-trimmed and space-trimmed) of the snapshot that
// plays that ROM song -- the user-visible name the capture carries. The canonical snapshot filename is
// baked beside it so a report or a test can name the capture a title (and its slot plan) came from.
//
// DUPLICATES ARE RESOLVED TO THE PLAIN BASE CAPTURE. This fixture set has several captures of the same
// song: looped variants ("102 Chrono Trigger (Looped).spc"), alternate takes ("205 Lavos' Theme
// (Extended).spc", "204 People Without Hope (Variant 1/2).spc", "216 Underground Sewer (No Water).spc",
// "999 Lavos Stirs (Faster).spc") and SFX-style "999" captures. The canonical choice is deterministic
// and prefers the capture whose ID666 title carries no capture annotation, because that annotation is
// the ripper's word, not the game's name: exclude "(Looped)" titles (case-insensitive); prefer a title
// with no parentheses at all; then prefer a filename without the "999" prefix; then the smallest
// filename. If every capture is annotated, the parentheses preference is skipped and the filename order
// decides (a capture family is never unresolvable). Song 24 therefore picks "102 Chrono Trigger.spc"
// with title "Chrono Trigger"; songs 13/45/47/52 pick the plain "Lavos' Theme", "People Without Hope",
// "Underground Sewer" and "Lavos Stirs" captures. The only baked titles that keep parentheses are the
// "Blackbird (Inside)"/"Blackbird (Outside)" rips, where the parentheses are part of the track name.
//
// TITLES ARE A CLAIM; UNMATCHED HEADERS KEEP "". Indices 0 and 83..94 are junk/false-positive V4 headers
// (a stray candidate and near-64-KiB garbage spans), not songs, so no name is invented for them: title
// "" and snapshot "". A UI must keep its positional placeholder for an empty title (e.g. "Song 84")
// instead of showing a blank.
//
// Counts: 95 slots, 82 matched songs, 82 non-empty and unique titles, 13 empty (unmatched).
// The header is expected to compile warning-free as C++20.

#pragma once

#include <cstddef>

namespace akseq::codec::snes {

// One title per ROM probe song index; "" when the header matched no snapshot.
inline constexpr std::size_t kCtRomSongTitleCount = 95;

inline constexpr const char* kCtRomSongTitles[kCtRomSongTitleCount] = {
    "",  // song 0
    "Memories of Green",  // song 1
    "Wind Scene",  // song 2
    "Corridors of Time",  // song 3
    "Rhythm of Wind, Sky and Earth",  // song 4
    "Ruined World",  // song 5
    "Guardia Millennial Fair",  // song 6
    "Far Off Promise",  // song 7
    "Secret of the Forest",  // song 8
    "Zeal Palace",  // song 9
    "Remains of the Factory",  // song 10
    "Ayla's Theme",  // song 11
    "Courage and Pride",  // song 12
    "Lavos' Theme",  // song 13
    "Morning Sunlight",  // song 14
    "Robo's Theme",  // song 15
    "Manoria Cathedral",  // song 16
    "Quiet Beach",  // song 17
    "Leene's Bell",  // song 18
    "Wings That Cross Time",  // song 19
    "Schala's Theme",  // song 20
    "Delightful Spekkio",  // song 21
    "A Shot of Crisis",  // song 22
    "Kingdom Trial",  // song 23
    "Chrono Trigger",  // song 24
    "Blackbird (Inside)",  // song 25
    "Blackbird (Outside)",  // song 26
    "Fanfare 1",  // song 27
    "Fanfare 2",  // song 28
    "At the Bottom of Night",  // song 29
    "Peaceful Days",  // song 30
    "A Strange Happening",  // song 31
    "Prison Tower",  // song 32
    "Truce Canyon",  // song 33
    "Strong Wind",  // song 34
    "The Hidden Truth",  // song 35
    "A Prayer to the Road that Leads",  // song 36
    "Huh?!",  // song 37
    "The Day the World Revived",  // song 38
    "Robo Gang Johnny",  // song 39
    "Battle with Magus",  // song 40
    "Boss Battle 1",  // song 41
    "Frog's Theme",  // song 42
    "Goodnight",  // song 43
    "Bike Chase",  // song 44
    "People Without Hope",  // song 45
    "Mystery of the Past",  // song 46
    "Underground Sewer",  // song 47
    "Presentiment",  // song 48
    "Undersea Palace",  // song 49
    "Last Battle",  // song 50
    "Lab 16's Ruin",  // song 51
    "Lavos Stirs",  // song 52
    "Earthquake",  // song 53
    "Burn! Bobonga!",  // song 54
    "Time Vortex",  // song 55
    "Primitive Mountain",  // song 56
    "World Revolution",  // song 57
    "Voice of Lavos",  // song 58
    "Sealed Door",  // song 59
    "Silent Light",  // song 60
    "Fanfare 3",  // song 61
    "Brink of Time",  // song 62
    "To Far Away Times",  // song 63
    "Confusing Melody",  // song 64
    "Mystic Chanting",  // song 65
    "Gato's Song",  // song 66
    "Rain and Flowing Water",  // song 67
    "Black Omen",  // song 68
    "Battle 1",  // song 69
    "Tyran Castle",  // song 70
    "Tsunami",  // song 71
    "Magus' Castle",  // song 72
    "First Festival of Stars",  // song 73
    "Fall of Zeal",  // song 74
    "Ocean Waves",  // song 75
    "Breath of Lavos",  // song 76
    "Epilogue ~ To Good Friends",  // song 77
    "Boss Battle 2",  // song 78
    "Rat-a-Tat-Tat It's... Mitsuda",  // song 79
    "Determination",  // song 80
    "Battle 2",  // song 81
    "Singing Mountain",  // song 82
    "",  // song 83
    "",  // song 84
    "",  // song 85
    "",  // song 86
    "",  // song 87
    "",  // song 88
    "",  // song 89
    "",  // song 90
    "",  // song 91
    "",  // song 92
    "",  // song 93
    "",  // song 94
};

// The canonical snapshot filename the title (and the slot plan) came from; "" when
// the header matched no snapshot.
inline constexpr const char* kCtRomSongSnapshots[kCtRomSongTitleCount] = {
    "",  // song 0
    "105 Memories of Green.spc",  // song 1
    "109 Wind Scene.spc",  // song 2
    "304 Corridors of Time.spc",  // song 3
    "220 Rhythm of Wind, Sky and Earth.spc",  // song 4
    "201 Ruined World.spc",  // song 5
    "106 Guardia Millennial Fair.spc",  // song 6
    "309 Far Off Promise.spc",  // song 7
    "111 Secret of the Forest.spc",  // song 8
    "305 Zeal Palace.spc",  // song 9
    "210 Remains of the Factory.spc",  // song 10
    "219 Ayla's Theme.spc",  // song 11
    "113 Courage and Pride.spc",  // song 12
    "205 Lavos' Theme.spc",  // song 13
    "103 Morning Sunlight.spc",  // song 14
    "209 Robo's Theme.spc",  // song 15
    "115 Manoria Cathedral.spc",  // song 16
    "999 Quiet Beach.spc",  // song 17
    "999 Leene's Bell.spc",  // song 18
    "310 Wings That Cross Time.spc",  // song 19
    "306 Schala's Theme.spc",  // song 20
    "214 Delightful Spekkio.spc",  // song 21
    "123 A Shot of Crisis.spc",  // song 22
    "121 Kingdom Trial.spc",  // song 23
    "102 Chrono Trigger.spc",  // song 24
    "999 Blackbird (Inside).spc",  // song 25
    "999 Blackbird (Outside).spc",  // song 26
    "120 Fanfare 1.spc",  // song 27
    "212 Fanfare 2.spc",  // song 28
    "303 At the Bottom of Night.spc",  // song 29
    "104 Peaceful Days.spc",  // song 30
    "108 A Strange Happening.spc",  // song 31
    "999 Prison Tower.spc",  // song 32
    "999 Truce Canyon.spc",  // song 33
    "999 Strong Wind.spc",  // song 34
    "122 The Hidden Truth.spc",  // song 35
    "116 A Prayer to the Road that Leads.spc",  // song 36
    "114 Huh_!.spc",  // song 37
    "206 The Day the World Revived.spc",  // song 38
    "207 Robo Gang Johnny.spc",  // song 39
    "224 Battle with Magus.spc",  // song 40
    "118 Boss Battle 1.spc",  // song 41
    "119 Frog's Theme.spc",  // song 42
    "110 Goodnight.spc",  // song 43
    "208 Bike Chase.spc",  // song 44
    "204 People Without Hope.spc",  // song 45
    "202 Mystery of the Past.spc",  // song 46
    "216 Underground Sewer.spc",  // song 47
    "101 Presentiment.spc",  // song 48
    "308 Undersea Palace.spc",  // song 49
    "314 Last Battle.spc",  // song 50
    "203 Lab 16's Ruin.spc",  // song 51
    "999 Lavos Stirs.spc",  // song 52
    "999 Earthquake.spc",  // song 53
    "221 Burn! Bobonga!.spc",  // song 54
    "999 Time Vortex.spc",  // song 55
    "218 Primitive Mountain.spc",  // song 56
    "313 World Revolution.spc",  // song 57
    "999 Voice of Lavos.spc",  // song 58
    "307 Sealed Door.spc",  // song 59
    "117 Silent Light.spc",  // song 60
    "215 Fanfare 3.spc",  // song 61
    "213 Brink of Time.spc",  // song 62
    "317 To Far Away Times.spc",  // song 63
    "223 Confusing Melody.spc",  // song 64
    "999 Mystic Chanting.spc",  // song 65
    "107 Gato's Song.spc",  // song 66
    "999 Rain and Flowing Water.spc",  // song 67
    "311 Black Omen.spc",  // song 68
    "112 Battle 1.spc",  // song 69
    "302 Tyran Castle.spc",  // song 70
    "999 Tsunami.spc",  // song 71
    "222 Magus' Castle.spc",  // song 72
    "315 First Festival of Stars.spc",  // song 73
    "999 Fall of Zeal.spc",  // song 74
    "999 Ocean Waves.spc",  // song 75
    "999 Breath of Lavos.spc",  // song 76
    "316 Epilogue ~ To Good Friends.spc",  // song 77
    "217 Boss Battle 2.spc",  // song 78
    "999 Rat-a-Tat-Tat It's... Mitsuda.spc",  // song 79
    "312 Determination.spc",  // song 80
    "211 Battle 2.spc",  // song 81
    "301 Singing Mountain.spc",  // song 82
    "",  // song 83
    "",  // song 84
    "",  // song 85
    "",  // song 86
    "",  // song 87
    "",  // song 88
    "",  // song 89
    "",  // song 90
    "",  // song 91
    "",  // song 92
    "",  // song 93
    "",  // song 94
};

// The title for a ROM probe song index, or nullptr outside the table or when empty.
[[nodiscard]] constexpr const char* ctRomSongTitle(int songIndex) noexcept {
  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kCtRomSongTitleCount) {
    return nullptr;
  }
  const char* const title = kCtRomSongTitles[static_cast<std::size_t>(songIndex)];
  return title[0] == '\0' ? nullptr : title;
}

// The canonical snapshot filename for a song index, or nullptr outside the table or
// when empty.
[[nodiscard]] constexpr const char* ctRomSongSnapshot(int songIndex) noexcept {
  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kCtRomSongTitleCount) {
    return nullptr;
  }
  const char* const snapshot = kCtRomSongSnapshots[static_cast<std::size_t>(songIndex)];
  return snapshot[0] == '\0' ? nullptr : snapshot;
}

}  // namespace akseq::codec::snes
