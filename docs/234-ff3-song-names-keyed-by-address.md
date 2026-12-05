# 234 — FF3 (NES) song names: the table was a playlist; it is now keyed by header address

**2026-12-05.** The user, 2026-11-29: *"A lot of the song names for FF3 are wrong though. should we instead go
by what their names are in the rom?"* They were right: 22 of the 65 rows of `kFf3SongNames` named a different
piece from the one the ROM plays at that number, and one more lacked its role name. The ROM stores no names at
all, so the answer was not "read the names from the ROM" but "find a name list the ROM can confirm" - and pin
it there. docs/41 §3 carries the corrected table and the evidence; this file is the round record.

## 234.1 The report, and the first measurement

"Elia, the Maiden of Water" ($03) was confirmed fixed on 2026-11-29 (the onset grace notes, `048f52ed`,
docs/41's sibling round), and the names complaint came in the same message. The names had never been checked
against anything but the list they came from: `tests/nes_rom.cpp` pinned `nesSongName(Ff3, 64) == "Crystal
Room"` - the same list restated, which is how an error gets a green test.

An ASCII scan of the 524,304-byte image finds no title. The game asks for music by number alone: event command
`$F8 nn` (handler `3B/B71C`), a song byte in each map's properties, the battle code. So a name table is an
assignment, and the only question worth asking is what pins each name to its number.

## 234.2 What was wrong

The FF3 column had been copied from the NSF's companion `.m3u` by line number (docs/41 §1, before this round:
"the FF3 authority"). Its first 43 lines are the ROM's `$00`-`$2A`. Its last 22 are the ROM's `$37`-`$40`, then
`$2B`, then `$2C`-`$36` - a rotation. Every name appeared exactly once, the numbered series were each complete,
and the count was 65, so every check the old docs/41 §3 called "independent" passed: the count, the shape of
the tail, the multi-part groups. All three are satisfied by any 65-row permutation that keeps the first 43
lines.

Two of the rows as the user saw them: "Boo (sound effect)" on `$3E`, whose data is the first part of the
final-battle theme (it shares square 2 and triangle with `$3F`); "Crystal Room" on `$40`, a one-channel piano
piece.

## 234.3 The keyed source

Quantam's "Final Fantasy III (NES) Sound Format" v1.0 (docs/38's [Q]) lists all 65 tracks as number, name,
`bank:header` and channel addresses. Addresses can be read against the image: `tests/nes_song_names` walks the
five segment tables of `kNesFf3TrackTables` and compares.

```
addresses: the spec's 65 headers and channel lists against the ROM's words
  65 of 65 header addresses, 65 of 65 channel lists
```

The spec's one erratum is the bank label on `$2B`-`$36` (bank `$36`, not `$39`: docs/38 §1.1). A first
transcription of its channel lists into the test put a noise channel's address in the triangle slot on three
headers (`$30`, `$32`, `$35` hold `$FFFF` for triangle and a real address for noise); the gate caught its own
table, which is the point of pinning against the image rather than against a document.

## 234.4 What the ROM says without the spec

Produced by the product's own `decodeNesRomSong` and pinned in the same test (`nes_song_names --facts`):

| fact | the corrected table | the old table |
|---|---|---|
| the fifth (kick) stream | on exactly `$07`, `$20`, `$28`, `$2A` - the fanfare and three battle pieces | same (confirms, does not correct) |
| a channel stream shared by two numbers | only `$3E`/`$3F` (square 2 `09:BF69`, triangle `09:BF71`), identical notes on both: Last Battle parts 1 and 2 | "Boo (sound effect)" / "Bahamut Flies About (sound effect)" |
| a "(sound effect)" row | `$30`-`$35`: 232-1,104 master ticks, 150 BPM (the driver default), no tempo write | "(sound effect)" on `$3B`: 24,768 ticks, 41 tempo writes |
| "The Everlasting World" | `$37`, `$3B`, `$3C`: 9,408 / 24,768 / 5,184 ticks | `$2B`, `$2F`, `$30`: 384 / 4,668 / 306 ticks |
| a header with no square 1 | `$39` (square 2, triangle, noise): Chocobo Forest | "The Boundless Ocean" |
| a header with one channel | `$40` (square 1 alone): Let's Play the Piano! | "Crystal Room" |

And from the event script, independently of both lists: events `$12` and `$13` play song `$35` immediately
before special animations `$0A` and `$0B` (`2D/A441`, `2D/A44A`) - "Bahamut Flies About (sound effect)" in the
corrected table, "Parting with a Companion" in the old one.

## 234.5 The fix

* `core/include/akseq/codec/nes/nes_song_names.h`: `$2B`-`$40` re-ordered to the ROM (22 rows moved, docs/41
  §3.5 has was/is for each); `$2A` "Battle 2" becomes "Battle 2 (Boss Battle)", the spec's role name in the
  table's existing "name (alternative)" form. The header's FF3 source paragraph now names the keyed source and
  says why the `.m3u` is spelling only.
* `tests/nes_rom.cpp`: the pin at song 64 was itself wrong; it now expects "Let's Play the Piano! (Piano
  Practice 1)" and a new pin puts the Crystal Room at 54.
* `docs/41`: §1's source table, §3 (all of it) and §4's "actual song number" column corrected; the test that
  separates an authority from a list is stated in §1.

## 234.6 The gate: `tests/nes_song_names` (ctest `nes_song_names`)

Written before the fix and run against the old table first, so that it is known to detect the defect:

```
old table:  57 checks, 34 failure(s)   (23 literal name pins, 6 sting lengths, 2 ending-theme lengths,
                                        3 names the decode's own facts vouch for)
new table:  57 checks, 0 failure(s)
```

It holds four things, in order: the spec's 65 header addresses and 65 channel lists against the ROM's words
(fixture-free constants in the test, compared with the image); that what the product lands for each number has
exactly the channels the header names, that the kick channel lands on exactly 7/32/40/42, and that every
stream two numbers share (same bank **and** address - tracks `$02` and `$1B` both hold `$A1DC` in different
banks and are different music) decodes to the same notes; the 23 re-keyed rows by literal string; and that
each name is the piece the decode can vouch for (a sting, a long ending, a one-channel piano piece). Without
the image the ROM parts SKIP (exit 3); the fixture-free part still checks 65 distinct names and each numbered
series once.

Two defects in the gate's own first draft were found by this discipline, both by reading a failure that should
not have been there: the channel count indexed the six-word row with the channel number (counting the header
address, skipping the last channel), and the shared-stream check compared addresses without the bank.

## 234.7 A stale pin found on the way

`tests/nes_rom` was already red at `ef255030` on a machine that has the FF1 image, and had been since
2026-10-17: it expected FF1 Ship's attack level to scale to the truncated `8 * 127 / 15` = 67, while `5a9bcf02`
had made the codec round (`(operand * 127 + 7) / 15` = 68) for measured reasons. The pin now expects the
rounded value. The product was not changed.

## 234.8 Verification

* **The gate, before and after.** `build-ui\tests\nes_song_names.exe`: 57 checks, 34 failures on the old
  table; 57 checks, 0 failures on the new one. `nes_rom`: 46 checks, 0 failures.
* **The per-push verifier** (`tools/verify_area.ps1`, which selected the `nes` and `core` areas for these
  paths): 40 of 40 tests passed in 187 s - `nes_ff1`, `nes_ff2`, `nes_ff3`, `nes_bank`, `nes_drivers`,
  `nes_hub`, `nes_to_akao`, `nes_volume`, `nes_notes`, `nes_ff3_grace`, `nes_song_names`, `nes_rom`, the
  `edit_*` and `effect_*` tests and the SNES tests the core regex pulls in.
* **In the application**, not only in the test. `build-ui\ui\akseq-qt.exe` was rebuilt from the changed
  header (`devbuild.ps1 -Target akseq-qt`, zero warnings) and driven headlessly:
  `--nes-rom "FF123NES/Final Fantasy III (Japan).nes" --nes-song N --screenshot <png> --exit-after 2500`
  prints the title the application itself resolves, through the same `nesSongName` call the song list
  uses. Song 64 prints "Let's Play the Piano! (Piano Practice 1)", 54 "Crystal Room", 52 "Boo (sound
  effect)", 62 "This is the Last Battle (Last Battle) -1-", 0 "Resting at the Inn". With the old table the
  same call returned "Crystal Room" for 64 - the row the gate's pin failed on.
* **Looked at.** `--shot-dialog songlistpane` photographs the list the user clicks: its last five rows read
  "The Everlasting World (Ending Theme) -1-", "Hazardous Short Music 1", "This is the Last Battle (Last
  Battle) -1-", "-2-", and "Let's Play the Piano! (Piano Practice 1)" marked Active, and the pane's header
  carries the selected title.
* **The user's executable.** The fix reaches `dist\8Cetra\8Cetra.exe` with the 0.8.18 package
  (`docs/releases/0.8.18.md`), where the same `--nes-rom` run is repeated on the packaged binary.

## 234.9 What this round is for

* **A name list without addresses is a claim.** "Song 44 is X" can only be believed; "song 44's header is at
  `36:8C8F` and its channels are at ..." can be read out of the image. Prefer the second, and when only the
  first exists, say so on the row.
* **Independent facts must be able to fail.** Each of the old docs/41's three facts was computed from the
  playlist. A fact that distinguishes the ROM from a playlist has to be measured on the ROM.
* **A test that restates the table cannot see a wrong table.** `nes_rom`'s "64 is the Crystal Room" was the
  `.m3u` quoted back. Pin names to what the decode produces, not to each other.
* **The user's "a lot of the song names are wrong" was a measurement.** It took one comparison against a
  keyed source to turn it into 22 rows.
