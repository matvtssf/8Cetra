# NES song names: what the ROM does not carry, and how to assign it anyway

The names live in `core/include/akseq/codec/nes/nes_song_names.h` and label the song picker
(`ui/shell.cpp`), the FF2 effect list and several tests. Two gates hold them to the ROM: `nes_song_names`
(`tests/nes_song_names.cpp`, the whole FF3 table against the image) and the name checks in `nes_rom`.

**Corrected 2026-12-05 (docs/234).** FF3's table was wrong in 22 of its 65 rows until then, because this
document named a playlist as its authority. Section 1's source table, all of section 3 and one column of
section 4 were rewritten; sections 0, 2, 5 and 6 are unchanged apart from the FF3 bullet in 6.

## 0. The problem, stated exactly

**Neither an iNES ROM nor an NSF stores a song's name.** An FF1/FF2/FF3 ROM holds a *track table*
whose entries are stream addresses (docs/36 §2.1, docs/37 §1.1, docs/38 §1.1) and nothing else; the
NSF's header records how many songs there are and nothing about what they are called. So "which name
belongs to song 7" is not a lookup, it is an assignment — and this document records the evidence that
makes the assignment safe rather than a guess.

## 1. The sources, and what each is worth

| source | what it gives | worth |
|---|---|---|
| **docs/36 §2.1** | FF1's ROM table decoded row by row, with the names the research already attached (Prelude, Prologue, Overworld, Ship, Airship, Town, Coneria, Dungeon 2–6, Shop, …) | the FF1 authority: **ROM order**, not album order |
| **docs/37 §1.1** | FF2's 31-entry table, likewise named | the FF2 authority |
| **Quantam's "Final Fantasy III (NES) Sound Format" v1.0** (docs/38's [Q]; romhacking.net document 880, full text at `github.com/TheRealQuantam/RetroDocs`) | all 65 FF3 tracks as **number, name, header address and channel addresses** | the FF3 authority, because it is the one source keyed by something the ROM can confirm: §3 |
| **the NSF's companion `.m3u`** (`nsfe2m3u`, *tagged by Warpstar*) | 65 names in the order a player lists them | **spelling only.** Until 2026-12-05 this row called it "the FF3 authority"; its tail is not in ROM order, and copying it by line number misnamed 22 rows (§3.1) |
| **the original-soundtrack track lists** (the Fandom pages, and the album booklets behind them) | the *album* order and the official English titles | a cross-reference for spelling and for anything the ROM table does not name — **never** a source of ROM ordering |

**The album order is not the ROM order**, and that is the trap. An album lists the pieces in the
order the soundtrack was assembled; the ROM's table is the order the game's sound driver indexes.
Labeling a picker from an album list would put the right names on the wrong songs. The same is true of
any playlist, which is what section 3 learned the hard way.

**The test that separates the two kinds of source:** a source that names song *N* and nothing else can
only be believed; a source that names song *N* **and where its data sits** can be read against the
ROM's pointer tables byte for byte. Only the second kind can be an authority.

## 2. The disassembly is the third witness, and the strongest one

The ROMs' own code asks for music **by track number** at the places the music changes
(`MusicPlay`/`Music_SetTrack` call sites in `scratch/ff1dis/bank_0D.asm` and
`scratch/quantam/ff3j.asm`; in FF3 the event command `$F8 nn`, handler `3B/B71C`). A scenario that
says "play track `$26` when the airship lifts off" names that track by its role, which is exactly the
assignment being asked for — and it is independent of any album or playlist. FF3's events `$12` and
`13` both play song `$35` immediately before a special animation (`2D/A441`, `2D/A44A`), which agrees
with the corrected table's "Bahamut Flies About (sound effect)" at `$35` and not with the
"Parting with a Companion" the old one had there.

## 3. FF3: the 65 songs, keyed by header address

The song number is the ROM's own, 0-based: `$00`-`$40` across the five segment tables of docs/38 §1.1
(banks `$37`, `$38`, `$36`, `$39`, `$09`). It is the number `decodeNesRomSong(rom, song)` and
`nesSongName(NesGame::Ff3, song)` take. An NSF player shows the same song one higher.

### 3.1 What went wrong

The table this section carried from 2026-10-11 to 2026-12-05 was the `.m3u` copied by line number, on
the strength of three "independent facts" that a playlist satisfies just as well as the ROM would:
the count (65), the shape of the last six entries (said to be sound effects; in the ROM they are two
parts of the ending theme, two of the final-battle theme, a short jingle and a piano piece), and the
multi-part groups (said to be "41/42/51/52 and 44/48/49", numbers that were read off the playlist's
own labels and never off the ROM). The user, 2026-11-29: *"A lot of the song names for FF3 are wrong
though."*

What the old table records about the playlist's order can still be read off it, now that the ROM's
order is known: its first 43 lines are the ROM's `$00`-`$2A`, and its last 22 are the ROM's `$37`-`$40`,
then `$2B`, then `$2C`-`$36`. Every name appeared exactly once, so nothing looked missing — only
misplaced. (The `.m3u` itself is no longer in the tree at the path this document used to cite.)

### 3.2 The keyed source, and how it is checked

Quantam's spec lists each track as number, name, `bank:header` and the channel addresses the header
holds. `tests/nes_song_names` (ctest `nes_song_names`) walks the ROM's five pointer tables itself and
compares: **65 of 65 header addresses and 65 of 65 channel lists are the ROM's own words.** The spec's
one erratum is the bank *label* on `$2B`-`$36` (they are in bank `$36`, not `$39`: docs/38 §1.1).

### 3.3 What the ROM says without the spec

Four facts, each produced by the product's own decode of the image and pinned in the same test:
* **the kick channel.** Four headers carry a fifth stream, and only those four land a percussion track:
  `$07`, `$20`, `$28`, `$2A` — the fanfare and the three battle pieces. "Battle 2" is at `$2A` in both
  tables, so this fact confirms rather than corrects; it is in the gate because a re-sorted table would
  break it.
* **a shared stream is the same music.** Exactly one pair of tracks shares channel data: `$3E` and `$3F`
  share square 2 (`09:BF69`) and triangle (`09:BF71`) and decode to identical notes on both. They are the
  first two parts of "This is the Last Battle" (docs/38 §1.1). The old table called them "Boo (sound
  effect)" and "Bahamut Flies About (sound effect)".
* **sound effects are stings.** The six rows the corrected table names "(sound effect)" (`$30`-`$35`)
  run 232-1,104 master ticks at the driver's default 150 BPM and never write a tempo. The old table had
  "(sound effect)" on `$3B`, a 24,768-tick piece with 41 tempo writes.
* **the ending theme is long.** "The Everlasting World" is `$37`, `$3B` and `$3C`: 9,408, 24,768 and 5,184
  master ticks. The old table put it on `$2B`, `$2F` and `$30`: 384, 4,668 and 306.

The evidence table for the twenty-three rows that changed (`nes_song_names --facts`; one NES tick is two
master ticks):

| # | name | header | ch | kick | end tick | notes | BPM | tempo writes |
|---|---|---|---|---|---|---|---|---|
| `$2A` | Battle 2 (Boss Battle) | `38:BCC0` | 5 | yes | 6,156 | 1,030 | 165 | 1 |
| `$2B` | Parting with a Companion | `36:8C8F` | 3 | | 384 | 32 | 90 | 4 |
| `$2C` | Added Companion | `36:8CD2` | 3 | | 384 | 33 | 137 | 3 |
| `$2D` | Hazardous Short Music 2 | `36:8D1A` | 3 | | 1,920 | 180 | 190 | 1 |
| `$2E` | Salonia (Megalopolis of Salonia) | `36:8DA2` | 3 | | 4,992 | 366 | 135 | 1 |
| `$2F` | The Boundless Ocean | `36:8F76` | 3 | | 4,668 | 345 | 110 | 1 |
| `$30` | Fall (sound effect) | `36:9128` | 3 | | 306 | 3 | 150 | 0 |
| `$31` | Danger (sound effect) | `36:9148` | 4 | | 1,104 | 27 | 150 | 0 |
| `$32` | Shattering (sound effect) | `36:919C` | 3 | | 240 | 23 | 150 | 0 |
| `$33` | Applause (sound effect) | `36:91C3` | 4 | | 252 | 24 | 150 | 0 |
| `$34` | Boo (sound effect) | `36:9201` | 2 | | 232 | 6 | 150 | 0 |
| `$35` | Bahamut Flies About (sound effect) | `36:9220` | 3 | | 290 | 11 | 150 | 0 |
| `$36` | Crystal Room | `36:924A` | 2 | | 1,560 | 256 | 95 | 1 |
| `$37` | The Everlasting World (Ending Theme) -2- | `39:B3B6` | 3 | | 9,408 | 1,080 | 145 | 1 |
| `$38` | Castle of Hain | `39:B876` | 3 | | 4,224 | 536 | 108 | 1 |
| `$39` | Chocobo Forest | `39:BA82` | 2 | | 384 | 19 | 150 | 0 |
| `$3A` | Let's Play the Piano Again! (Piano Practice 2) | `39:BABF` | 2 | | 768 | 27 | 250 | 1 |
| `$3B` | The Everlasting World (Ending Theme) -3- | `09:B40C` | 4 | | 24,768 | 3,650 | 130 | 41 |
| `$3C` | The Everlasting World (Ending Theme) -1- | `09:BCC7` | 2 | | 5,184 | 280 | 80 | 9 |
| `$3D` | Hazardous Short Music 1 | `09:BE7F` | 3 | | 1,536 | 132 | 150 | 0 |
| `$3E` | This is the Last Battle (Last Battle) -1- | `09:BF14` | 3 | | 786 | 126 | 70 | 1 |
| `$3F` | This is the Last Battle (Last Battle) -2- | `09:BFA5` | 3 | | 786 | 126 | 120 | 1 |
| `$40` | Let's Play the Piano! (Piano Practice 1) | `09:BFB4` | 1 | | 816 | 18 | 120 | 1 |

### 3.4 The table

| # | name | # | name |
|---|---|---|---|
| `$00` | Resting at the Inn | `$21` | The Way to the Top (The Road to the Mountain Top) |
| `$01` | The Prelude | `$22` | Sailing Enterprise (The Enterprise Goes Out to the Sea) |
| `$02` | Crystal Cave (Into the Crystal Cave) | `$23` | The Invincible (Giant Battleship Invincible) |
| `$03` | Elia, the Maiden of Water | `$24` | Tower of Owen |
| `$04` | Lute of Noah | `$25` | The Crystal Tower |
| `$05` | Return of the Warrior | `$26` | Let Me Know the Truth (House of Doga and Une) |
| `$06` | Town of Water (Town of Alm) | `$27` | Forbidden Land (Forbidden Land Eureka) |
| `$07` | Fanfare (Victory Fanfare) | `$28` | This is the Last Battle (Last Battle) -3- |
| `$08` | Chocobos! (Chocobo Theme) | `$29` | The Dark Crystals |
| `$09` | Good Ol' Fellows (Four Old Men's Theme) | `$2A` | Battle 2 (Boss Battle) |
| `$0A` | Go Above the Clouds! (The Enterprise Flies Through the Sky) | `$2B` | Parting with a Companion |
| `$0B` | Cute Little Tozas (Village of Little People, Tozas) | `$2C` | Added Companion |
| `$0C` | Jinn, the Fire (Jinn's Curse) | `$2D` | Hazardous Short Music 2 |
| `$0D` | Living Forest | `$2E` | Salonia (Megalopolis of Salonia) |
| `$0E` | Hazardous Short Music 3 | `$2F` | The Boundless Ocean |
| `$0F` | Beneath the Horizon (Undersea Shrine) | `$30` | Fall (sound effect) |
| `$10` | Time Remains (Village of the Ancients) | `$31` | Danger (sound effect) |
| `$11` | Vegies of Geasal (Geasal's Vegetables) | `$32` | Shattering (sound effect) |
| `$12` | In the Covert Town (Hidden Village of Falgabard) | `$33` | Applause (sound effect) |
| `$13` | The Requiem (Requiem) | `$34` | Boo (sound effect) |
| `$14` | Opening Theme | `$35` | Bahamut Flies About (sound effect) |
| `$15` | Deep Under the Water (Submarine Nautilus) | `$36` | Crystal Room |
| `$16` | Shrine of Nept | `$37` | The Everlasting World (Ending Theme) -2- |
| `$17` | Item Get | `$38` | Castle of Hain |
| `$18` | Garuda Defeat | `$39` | Chocobo Forest |
| `$19` | Big Chocobo! (Fat Chocobo Discovered) | `$3A` | Let's Play the Piano Again! (Piano Practice 2) |
| `$1A` | Swift Twist | `$3B` | The Everlasting World (Ending Theme) -3- |
| `$1B` | Good Morning! (Une's Morning Exercise) | `$3C` | The Everlasting World (Ending Theme) -1- |
| `$1C` | Dancer's Dance | `$3D` | Hazardous Short Music 1 |
| `$1D` | The Dungeon (Dungeon) | `$3E` | This is the Last Battle (Last Battle) -1- |
| `$1E` | Eternal Wind | `$3F` | This is the Last Battle (Last Battle) -2- |
| `$1F` | My Home Town (Hometown of Ur) | `$40` | Let's Play the Piano! (Piano Practice 1) |
| `$20` | Battle 1 | | |

The parenthesised second name is the alternative title the `.m3u` carries; the first is the one a
track row shows. `$00`-`$29` were never wrong. `$2A` kept its piece and gained the spec's role name
("Boss Battle"): of the two battle themes it is the one for bosses. FF1's and FF2's names are not
repeated here — they are in docs/36 §2.1 and docs/37 §1.1, in the ROM's own order, which is what the
picker needs.

### 3.5 The twenty-two rows that moved

| # | was | is |
|---|---|---|
| `$2B` | The Everlasting World (Ending Theme) -2- | Parting with a Companion |
| `$2C` | Castle of Hain | Added Companion |
| `$2D` | Chocobo Forest | Hazardous Short Music 2 |
| `$2E` | Let's Play the Piano Again! (Piano Practice 2) | Salonia (Megalopolis of Salonia) |
| `$2F` | The Everlasting World (Ending Theme) -3- | The Boundless Ocean |
| `$30` | The Everlasting World (Ending Theme) -1- | Fall (sound effect) |
| `$31` | Hazardous Short Music 1 | Danger (sound effect) |
| `$32` | This is the Last Battle (Last Battle) -1- | Shattering (sound effect) |
| `$33` | This is the Last Battle (Last Battle) -2- | Applause (sound effect) |
| `$34` | Let's Play the Piano! (Piano Practice 1) | Boo (sound effect) |
| `$35` | Parting with a Companion | Bahamut Flies About (sound effect) |
| `$36` | Added Companion | Crystal Room |
| `$37` | Hazardous Short Music 2 | The Everlasting World (Ending Theme) -2- |
| `$38` | Salonia (Megalopolis of Salonia) | Castle of Hain |
| `$39` | The Boundless Ocean | Chocobo Forest |
| `$3A` | Fall (sound effect) | Let's Play the Piano Again! (Piano Practice 2) |
| `$3B` | Danger (sound effect) | The Everlasting World (Ending Theme) -3- |
| `$3C` | Shattering (sound effect) | The Everlasting World (Ending Theme) -1- |
| `$3D` | Applause (sound effect) | Hazardous Short Music 1 |
| `$3E` | Boo (sound effect) | This is the Last Battle (Last Battle) -1- |
| `$3F` | Bahamut Flies About (sound effect) | This is the Last Battle (Last Battle) -2- |
| `$40` | Crystal Room | Let's Play the Piano! (Piano Practice 1) |

Run against the old table, `nes_song_names` fails 34 of its 57 checks: the 23 literal name pins and
the sting and ending-theme lengths above. Against the corrected table it passes 57 of 57.

## 4. The Zophar's Domain NSF listings (user-supplied): playlist order, not ROM order

The three Zophar's Domain NSF pages were checked against the ROM numbering, and they are **playlist
order, not ROM order** — §1's trap, demonstrated rather than asserted. Their FF3 page is the clearest
case, because the corrected §3 gives the ROM numbering to compare against (song numbers here are the
NSF's, one higher than the ROM's):

| Zophar's FF3 position | name | the ROM's actual song number |
|---|---|---|
| 1 | The Prelude | **2** (`$01`; song 1 is "Resting at the Inn") |
| 5 | Crystal Room | **55** (`$36`) |
| 41 | Good Ol' Fellows | **10** (`$09`) |
| 42 | In the Covert Town | **19** (`$12`) |
| 43 | Salonia | **47** (`$2E`) |

(Two values in that column first read 65 for the Crystal Room and 57 for Salonia; they had been read
off the `.m3u`, which is the error §3.1 describes. The Zophar listing is wrong about the ROM's order
either way.)

So a picker must **not** be labelled from those pages. What they are genuinely good for:

* **Corroborating the repertoire.** Every piece they list is one the ROM's tables decode, and the
  counts line up with the rips: FF1's listing has 23 entries, which is the NSF's 23 songs (the ROM's
  24th is the Prelude duplicate, docs/36 §2.1), and FF2's has 23 plus five `SFX` rows, which is the
  NSF's rebuilt table with the Silence track dropped (docs/37 §1.1).
* **Better names for FF1's dungeon tracks — a real gap in §3.** docs/36 §2.1 calls them `Dungeon 1`
  through `Dungeon 6`, which are GilGalad's placeholders; the Zophar listing carries the actual
  places: *Temple of Chaos*, *Matoya's Cave*, *Gurgu Volcano*, *Floating Castle*, *Undersea Shrine*,
  *Cornelia Castle* (docs/36's `Coneria`), *Menu Screen*, *Battle Scene*, *Victory*, *Dead Music*,
  *Save Music*. **Assigning them is not a transcription job**: the two lists are in different orders,
  so which dungeon is the Volcano has to be settled by matching each ROM track's *content* — its
  opening, tempo and loop shape — against the piece, which is the same discipline §2's disassembly
  witness provides. Until that is done, `nes_song_names.h` keeps docs/36's names, because a wrong
  place name is worse than a numbered one.

## 5. The audio route the user proposed, and what it needs

The user's suggestion for settling the dungeon names — download the per-track MP3s and identify each
against the ROM's own playback — is the right *kind* of evidence, because it is independent of every
list's ordering: it compares the music itself.

**The tooling was probed rather than assumed (2026-10-10), and one half of it is missing:**

| step | status |
|---|---|
| fetch a per-track MP3 | **works**: `https://fi.zophar.net/soundfiles/nintendo-nes-nsf/final-fantasy/4%20-%20Main%20Theme.mp3` returns HTTP 200, `audio/mpeg`, 2,721,007 bytes; the file name carries the piece's name (§4's ordering trap does not apply, because the name comes with the audio) |
| decode MP3 to PCM | **NOT AVAILABLE**: this machine's Python has `numpy` and the stdlib `wave` only — no `ffmpeg` on PATH and none of `soundfile`, `librosa`, `pydub`, `audioread`, `scipy` |
| render the ROM's own track to PCM | available in principle: the decoders already produce each track's note stream (pitch, tick, duration), and the project renders ROM audio headlessly through Mesen (`tools/mesen_launch.ps1`, per the repo's MOTW discipline) — either path yields a WAV that `wave` + `numpy` can analyse |
| compare fingerprints | routine once both sides are PCM: pitch contour + onset times, compared allowing for octave and tempo |

So the *render* side needs no new dependency and only the *reference* side is blocked. Three honest
ways forward, in the order I would try them:

1. **Ask for an MP3 decoder** (or a trusted tool that writes WAV): `pip install miniaudio` is a
   self-contained decoder, but this project does not install packages mid-round without the user's
   say-so, and the repo forbids launching downloaded binaries.
2. **Get the reference as WAV instead of MP3.** The pieces are also distributed as audio the
   project's own tooling can already read, and the *user* can point at a local album rip — the user
   supplied the ROMs and the `.m3u` the same way.
3. **Skip audio for FF1's dungeons and use the disassembly**, which is already in the repo and is the
   strongest witness §2 describes: the game asks for a track by number where the music *changes*, and
   the map/scenario it is called from is a known place. That names `Dungeon 1`-`Dungeon 6` by
   evidence rather than by resemblance, and needs nothing downloaded.

   **THE MECHANISM IS NOW TRACED (2026-10-10), and it is a two-table chain** in
   `scratch/ff1dis/bank_0F.asm`:
   `cur_map` -> `lut_Tilesets` -> `cur_tileset` -> **`@lut_TilesetMusicTrack`** -> `music_track`
   (bank_0F line 3736-3739, table at line 3763):
   ```
   @lut_TilesetMusicTrack:  .BYTE $47, $48, $49, $4A, $4B, $4C, $4D, $4E
   ```
   So the eight tilesets are exactly the eight tracks docs/36 names `Town`, `Coneria`,
   `Dungeon 1`-`Dungeon 6`. **The map indices themselves come from the warp tables**
   (`lut_EntrTele_Map`, `lut_NormTele_Map`, bank_0F lines 412/2252) and the maps are not labelled in
   the disassembly, which is what still stands between this and the six place names: the missing
   column is the game's own map list, not the music engine. With it, naming `$49`-`$4E` is a lookup
   through two tables rather than any resemblance- or audio-matching at all.

   **The first attempt's lesson stands**: a blind grep for the track ids (`$44`, `$45`, …) does not
   work — `scratch/ff1dis/bank_01.asm` alone has dozens of `.BYTE $44` lines and they are **map
   data**, not music requests. The driver is entered through `CallMusicPlay_L`/`MusicPlay` (bank `$0B`
   around line 1679, bank `$09` line 4682), and the *stores into `music_track`* are the requests —
   those the disassembly already comments with their roles ($41 "crystal theme", $42 "bridge scene
   music", $43 "epilogue music", $44 "overworld theme", $45 "the ship music", $46 "airship music",
   $54 "fanfare"), which is why docs/36's existing trigger list is trustworthy.

**Nothing was downloaded.** Fetching ~60 MB of MP3s that nothing on this machine can decode would be
waste, so the blocker is recorded instead of the bytes.

## 6. What the picker does with this

* FF1: `docs/36 §2.1`'s rows, indexed by ROM track id `$41`–`$58` minus `$41` — the same order
  `decodeFf1Song` walks, so a row's name is its index into that table.
* FF2: `docs/37 §1.1`'s rows, indexed the same way (`$00`–`$1E`).
* FF3: §3.4 above, indexed by the ROM's 0-based song number, which is what `decodeNesRomSong` and
  `nesSongName` both take. The table is pinned to the image by `tests/nes_song_names`; a row may only
  be renamed by changing that test's pin in the same commit, with the evidence beside it.
* Where a name is uncertain — anything whose assignment rests on a list alone — the row should say
  so rather than assert a title, and the disassembly call site is what settles it.
