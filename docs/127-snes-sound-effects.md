# 127 — SNES sound effects: the resident banks of FF4, FF5 and FF6

**Status: implemented and verified (2026-10-22, docs/124 W3).** The work adds `listSoundEffects` and
`decodeRomSoundEffect` to the three SNES import drivers. This document is the evidence: where each bank's
bytes are in the cartridge, how the resident image maps to ARAM, how many effects there are, how they
decode, and what is deliberately not claimed.

The test that pins every number below is `tests/snes_sfx.cpp` (`ctest -R snes_sfx`). The scripts that
produced the numbers are in `scratch/sfx/` — named per measurement, and the ones worth re-running are
`ff4_probe.py`, `ff4_semantics.py`, `ff6_resident_block.py`, `ff6_entries.py`, `ff6_jumps.py`,
`resident_map.py`, `page_table.py`, `census3.py`, `pinned.py`.

---

## 1. The shape of the problem, and the one method that solved it

A SNES song is a ROM structure: FF4 has a catalogue of song scripts in the cartridge and FF6 has V4
headers there. **A sound effect has no such header.** It exists only as bytes the SPC driver walks from a
pointer the game CPU handed it, and those bytes are resident in ARAM because the driver cannot read the
cartridge.

So no scan for song-shaped data can find effects, and that is why docs/124's lead ("find the actual SFX
sequence data/table") needed a different instrument. The one used here is the technique docs/44/45 already
used for FF5 music:

1. Load every `.spc` capture of a game (67 FF4, 68 FF5, 166 FF6 in this tree).
2. A 256-byte ARAM page that is **byte-identical in every capture** is not song data; it is uploaded at
   boot and resident. Pages that are identical in (nearly) every capture are collected.
3. Each resident page is matched against the ROM. A run of resident pages whose ROM offsets are also
   consecutive is **one boot-time upload**: an ARAM range with a known ROM source.
4. The resulting map was then read for the one structure every AKAO SNES driver needs for effects: a table
   of command-stream addresses in a resident data area.

The map (`scratch/sfx/page_table.py`) is:

| game | resident ARAM | ROM source | what it is |
|---|---|---|---|
| FF4 | `$0800`–`$1900` | `0x020687`–`0x021787` | the V1 driver |
| FF4 | `$B300`–`$CA00` | `0x022258`–`0x023958` | **the effect bank: 0x1700 bytes of V1 command streams** |
| FF4 | `$CA70`–≈`$CBEA` | `0x02187C`– | the resident boot samples (7 tiny SFX/drum samples; DIR at ROM `0x021858`) |
| FF4 | `$FD00`–`$FF00` | `0x0239CC`–`0x023BCC` | **the 128-entry effect table** |
| FF5 | `$0200`–`$1900` | `0x04064F`–`0x041C4F` | the V3 driver |
| FF5 | `$2C00`–`$4800` | `0x041F97`–`0x043B97` | **the effect bank: 0x400-byte table + 0x1800 bytes of streams** |
| FF5 | `$4800`– | `0x041E41`–`0x041F97` | resident samples |
| FF6 | `$0200`–`$19B6` | `0x050710`–`0x051EC6` | the V4 driver (docs/49) |
| FF6 | `$2C00`–`$4800` | `0x05205E`–`0x053C5E` | **the effect bank: 0x400-byte table + 0x1800 bytes of streams** |

FF5 and FF6 turn out to share the architecture exactly: the same ARAM base (`$2C00`), the same table size
(0x400 bytes = 256 entries of two `u16`), the same stream area (`$3000`–`$4800`). FF4 is the older engine
and puts its bank at `$B300` with its table at `$FD00`.

## 2. FF6 — the bank the driver's own SFX jumps point at

**The table is at ARAM `$2C00` (ROM `0x05205E`), 256 entries of two little-endian `u16`:**
`entry[n] = (word[$2C00 + 4n], word[$2C00 + 4n + 2])`.

**The driver's own handlers index it, and that is the identification.** The command table (docs/49 §4)
lists `$E9 JumpToSfxLo` (ARAM `$1602`) and `$EA JumpToSfxHi` (ARAM `$1606`). Disassembled from the
cartridge (`scratch/ff6/C/dis_dump.py 1600 1640`):

```
$1602  mov y,#$00      ; E9
$1604  bra +2
$1606  mov y,#$02      ; EA
$1608  call $1616      ; A = operand
...
$1616  mov $93,#$00
$1619  asl a / rol $93 / asl a / rol $93     ; operand * 4
$1621  mov a,y / mov y,#$2C
$1624  addw a,$92                            ; + $2C00
$1626  movw $92,a
$162a  mov a,($92)+y                         ; low byte of the destination
$162e  mov a,($92)+y                         ; high byte
```

i.e. `E9 n` reads the `u16` at `$2C00 + 4n` and `EA n` reads the `u16` at `$2C00 + 4n + 2`, writes it into
the track pointer and continues there (a null destination ends the track). **That is the effect table.**
No music song in the 77-song census contains `$E9`/`$EA`, which is consistent with a table that exists for
the effects path.

**The streams are in the driver's own command format.** Walking each table pointer with the ROM's own
62-byte operand-width table (ARAM `$18F9` = ROM `0x051E09`) and the corrected End set
`$EB–$EF`, `$FD–$FF` terminates **250 of 250** first pointers and 231 of 231 second pointers.

**Fifty-one effects end in a jump**, and this is handled rather than ignored. An effect stream can end with
`$E9 n`/`$EA n`, which transfers control to another stream in the same bank. The music decoder deliberately
treats `$E9`/`$EA` as a no-op (no song uses them), so the new path **flattens** each effect's stream before
decoding: on a jump it resolves the destination through the same table and appends the target's bytes. The
jump graph was measured (`scratch/sfx/ff6_jumps.py`): **79 streams contain jumps, 48 distinct destinations,
0 cycles, all 79 reach an End** — so flattening is exact (the driver's jump is one-way and the tail is
played once).

**Listed: 250 effects** (six ids have a null first pointer and are not listed). **All 250 decode**
(478 tracks, 2 223 source notes). Addresses are real ROM offsets: effect `0x00`'s first stream is ROM
`0x05245E`; the table itself is ROM `0x05205E`.

**Pinned decodes** (`tests/snes_sfx.cpp`, all from the shipped decoder):

| effect | tracks | source notes |
|---|---|---|
| `0x00` | 2 | 2 |
| `0x05` | 2 | 3 |

## 3. FF5 — the same bank, older driver

**Table at ARAM `$2C00` (ROM `0x041F97`), streams from ARAM `$3000` (ROM `0x042397`), block length
`0x1C00`.** The structure is the same 256 × two `u16` table; the driver is V3, so the operand-width table
is the driver's own 46-byte table at ARAM `$1887`, and the end opcodes are V3's: `$F2`, `$FC`–`$FF` end a
track while `$F0`/`$F1` are LoopStart/LoopEnd.

**The streams use no `$FA`/`$F9` jumps** (measured over every stream: 0), and this is what makes the decode
placement lossless; see §5.

**Listed: 176 effects** (80 ids have a null first pointer). **All 176 decode** (330 tracks). The two pinned
decodes: effect `0x01` → 2 tracks / 12 source notes; effect `0x08` → 1 track / 1 source note.

**A note on looping effects.** An effect whose stream has an infinite loop (fire, wind) is converted by the
same loop-expansion law the music path uses, so its `Sequence::noteCount` can be much larger than its
source note count (one looping note over a window). The test pins the **source note-event count**, which is
the transcription, and the sequence's expanded tally is printed but not pinned. Measured over the 176
effects: 1 850 769 expanded notes from the loop repeats against 2 571 source note events — the effects
themselves are short.

## 4. FF4 — the V1 bank at `$B300` and the table at `$FD00`

**The effect start routine is at ARAM `$15AD` (ROM `0x021434`).** Disassembled from the cartridge, it:

```
$15B6  mov a,$F6              ; APU port 2
$15B8  mov $023D,a / mov $023F,a
$15BE  mov $22,#$00
$15C1  mov $23,#$FD           ; dp $22/$23 = $FD00
$15C4  mov a,$F5              ; APU port 1 = the effect id
$15C6  mov y,#$04 / mul ya    ; id * 4
$15C9  addw a,$22             ; $FD00 + 4*id
$15CB  movw a,$22
$15D7  mov x,#$1C / mov $8D,#$40
...
$15E0  mov a,($22)+y ...      ; read the entry's two u16s
```

It starts one voice per entry word, and its validity checks are part of the format: an entry whose two
words are **equal** is an empty slot, and the same equality check is applied between one entry's second
word and the next entry's first word. That rule is implemented in `ff4SoundEffects` exactly as the routine
does it, and it is why the list is 126 rows rather than 128: **ids `0x00` and `0x4F` are empty slots** and
are not listed as effects. (The routine reads past the table for the last id; this build treats that cell as
null, which only matters if id `0x7F`'s second voice were invalid, and it is not.)

**The bank is 0x1700 bytes of V1 command streams at ROM `0x022258` (ARAM `$B300`), walked with the V1
operand table from docs/24 §1.2.** The end opcodes are V1's `$F1` plus the `$F7`–`$FF` End duplicates.
**126 listed effects, all 126 decode** (225 tracks, 1 205 notes). Pinned decodes: effect `0x01` →
2 tracks / 17 source notes; effect `0x11` → 2 tracks / 16 source notes.

## 5. How a headerless effect is decoded: a synthesised machine state

Each decode assembles the ARAM the driver would be in, then calls the **existing** per-game decoder, so
the conversion is the same law the music import uses rather than a second translation:

* **FF4** — a synthetic `.spc`: the driver image (ROM `0x020687`, 0x1800 bytes) to ARAM `$0800`, the
  effect bank (ROM `0x022258`) to `$B300`, and the effect's voices as the eight track pointers at ARAM
  `$2000`. Then `decodeSpcToFf7` (the normal `.spc` path).
* **FF5** — a synthetic `.spc`: the shared generated driver image (`kFf5DriverImage`, ARAM `$0000–$1AFF`),
  the effect bank to `$2C00`, the effect's streams **copied unchanged** to scratch ARAM `$8000` and the
  zero-page track pointers written to them. Then `decodeFf5SpcSong` (the normal snapshot decode) with
  `recoverTrueTrackStarts = false` — the recovery pass exists for real snapshots whose dp pointers are live
  cursors, and would replace pointers this code wrote, with the song's converter after it.
  The copy is needed because the snapshot probe identifies FF5 by a well-spaced eight-pointer array
  (≥2 distinct in-region starts, minimum gap 8 bytes); an effect's real streams can be 1–7 bytes apart and
  a one-voice effect leaves one pointer, which the probe refuses. Copying is lossless because the streams
  contain no `$FA`/`$F9` jumps (measured: 0), so no address inside a stream depends on its location.
* **FF6** — a synthetic 64 KiB ARAM: the real driver image at `$0200`, the real effect bank at `$2C00`, the
  flattened voice streams in a pool at `$4A00`, and a V4 header at `$1C00` (`D = $1C24`, `E = $5C24`) whose
  eight pointers name the flattened streams. Then `decodeFf6AramSongToFf7`, the normal `.spc`-ARAM decode.

The scaffolding is stated rather than hidden: the decode carries a diagnostic naming the bank, the ROM
offset, the effect id and the voice count, and the test asserts that diagnostic exists.

## 6. Counts and addresses, as pinned

| game | table ROM | bank data ROM | listed | verified | decodes | tracks | source notes |
|---|---|---|---|---|---|---|---|
| FF4 | `0x0239CC` (ARAM `$FD00`, 128×2 `u16`) | `0x022258` (ARAM `$B300`, 0x1700 B) | **126** | **126** | 126/126 | 225 | 1 205 |
| FF5 | `0x041F97` (ARAM `$2C00`, 256×2 `u16`) | `0x042397` (ARAM `$3000`, 0x1800 B) | **176** | **176** | 176/176 | 330 | 2 571 |
| FF6 | `0x05205E` (ARAM `$2C00`, 256×2 `u16`) | `0x05245E` (ARAM `$3000`, 0x1800 B) | **250** | **250** | 250/250 | 478 | 2 223 |

Rows are **effect ids** (`SnesImportSong::index`), the same number the game's own code uses. `address` is
the first stream's real ROM offset and `length` is the flattened/extent byte count; `addressIsAram` is
false because the bytes really are in the cartridge (they are resident in ARAM only because the driver
copied them there at boot).

**The music list is untouched.** `listSongs`, `decodeRomSong` and every music index are unchanged; the
test asserts the whole music list (count, indexes, addresses, titles) is identical before and after the
effects path runs, and that a music song still decodes. The new members are separate members on the same
driver, as docs/124 §124.1 D3 requires.

**No fabricated rows.** Ids with no playable entry are omitted, not invented: FF4 `0x00`/`0x4F` (empty
slots by the driver's own rule), FF5 80 ids with a null first pointer, FF6 6 ids with a null first pointer.
An image whose table is absent or moved gives **zero rows** (the offsets are validated by their pointers
landing in the resident bank; the test feeds an image with the table zeroed and requires an empty list and
a named refusal).

## 7. The playback bank — what makes a decoded effect SOUND

A decoded effect keeps its **source program numbers** when the caller supplies no instrument mapping,
which is what the Song List's effect preview does: the three decode paths set the converters'
`replaceSoundbank` switch (their own "keep the source program numbers" mode) for exactly that case, so an
effect is heard as the cartridge would have played it rather than arranged onto FF7 programs. The program
operands measured from the decoded pinned effects (test output): FF4 effect `0x01` emits `0, 0, 2`; FF6
effect `0x05` emits `3, 5`; FF5 effect `0x08` emits `6`, and FF5 effect `0x01` emits `33, 3` — the `33` is
the FF5 converter's **default program for a voice whose stream carries no explicit `$EA` ProgramChange**
(measured: that voice's source stream has none), not a resident slot.

The shells' bank call must therefore be chosen per game — **the music call is wrong for effects**:

| game | call that makes an effect play | status |
|---|---|---|
| FF6 | `akseq::play::buildSnesRomSlotBankForImport(rom, 0)` (equivalently `akaoSnesBankForImport("ff6", rom, {}, "<a real FF6 song title>")`) | **works unchanged.** The FF6 builder's program map is per song, but **programs 0–7 map to the same eight rows in all 77 songs** (`ff6_slot_map_generated.h` rows 0–7 are `1,2,3,4,5,6,7,8` everywhere) — those eight rows are the eight resident samples (`ff6_sample_library_generated.h`: "the eight resident samples (directory slots 0-7) are the first 8 rows here"). So any valid song index gives a correct bank for an effect. Passing an effect title (`"Sound Effect 0xNN"`) to `buildFf6BankForImport` returns **null** ("the song is not one of the 77") and the shell falls back to the FF7 bank. |
| FF5 | `akaoSnesBankForImport("ff5", rom, {}, nullptr)` / `buildFf5BankForImport(rom, {}, &detail)` | **plays.** With no snapshot/title the builder loads its whole 40-row library; its program map stays empty and the player's documented `program % articulationCount` rule maps programs 0–4 onto library rows 0–4, which are the measured resident SFX samples (sfx1–sfx5). Programs 5–7 (used by the effects) land on library rows 5–7, whose identity as resident slots is **not established**, and a voice with no explicit program change carries the converter's default program 33, which lands on an unrelated row — both stated as caveats, not claimed. |
| FF4 | `buildFf4BankForImport(rom, {}, &detail)` | **plays, but not faithfully.** That builder enumerates the cartridge's 22 instruments (ids 1–22); the effect programs 0–6 are the **resident boot SFX samples** (sample ids 100–106 in `FF4SNES/names.json`, BRR at ROM `0x02187C`, DIR at ROM `0x021858`), which are not rows of that bank. The player's fallback then maps programs 0–6 to rows 0–6 = cartridge samples 1–7 (harp/snare/bass drum/strings…): the notes are right and the timbre is wrong. |

**Requested play-side addition (FF4, and optionally FF5)**, for the Lead because `play/` is not W3's file:

```cpp
// core/include/akseq/play/akao_bank.h
// Rows = the game's resident (boot-loaded) sound-effect samples; programMap[slot] = row for slots 0..7.
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSnesResidentSfxBankForImport(
    std::string_view driverId, std::span<const std::uint8_t> rom, std::string* detail = nullptr);
```

Sources the rows can be built from, already measured: FF4 — DIR table ROM `0x021858` (8 (start,loop)
pairs of ARAM addresses) whose BRR bytes sit at ROM `0x02187C` (`ARAM = ROM − 0x01FE87` for that block);
FF5 — `kFf5LibrarySamples` rows 0–6 are the residents (`ff5_sample_library_generated.h` header: the
residents follow `ROM = 0x03D641 + ARAM`), and the effect programs 0–7 name DIR slots 0–7.

Until that lands, the honest shell behaviour is: FF4 effects list and open with correct notes and wrong
samples; the Song Info / bank line should say so rather than present the FF7 fallback as success.

## 8. Play-side bank: the shell plays an effect through the RESIDENT-SFX bank

A decoded effect carries the cartridge's **resident sample slot numbers**, which is what the drivers'
own effect streams select (§7). The per-song music builders are wrong for that by construction, so the
shell calls one dedicated builder for effects:

```cpp
// core/include/akseq/play/akao_bank.h
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSnesResidentSfxBankForImport(
    std::string_view driverId, std::span<const std::uint8_t> rom, std::string* detail = nullptr);
// core/src/play/snes_auto_bank.cpp
```

One articulation per resident sample, `programMap[slot] = row`, sample payloads through the same
`decodeBrr → transcodeSnesBrrSample → encodeSpuAdpcm` pipeline every other SNES bank uses, and the
library/DIR's own loop flags. The rows are measured, ROM-resident data:

| driver | resident rows | first payload (ROM) | loop flags |
|---|---|---|---|
| `ff4` | **6** (`FF4SNES/names.json` ids 100–106; the 7th DIR entry has no END-flagged BRR payload) | `0x02187C` | the boot DIR's own loop offsets |
| `ff5` | **8** (DIR slots 0–7, the same eight sample payloads as FF6) | `0x041E41` | DIR loops; 6 one-shot, 2 looped |
| `ff6` | **8** (library rows 0–7 — "the eight resident samples … are the first 8 rows here") | `0x051EC9` | library `hasLoop`/`loopOffset`; 5 one-shot, 3 looped |

The music builders cannot serve these rows:
* `buildFf4BankForImport` enumerates the cartridge's 22 instruments (ids 1–22); the resident rows are not
  in that table, so an effect would fall back to sample rows 1–7 (wrong timbre);
* `buildFf5BankForImport` fills `programMap` only from a song's snapshot, so without a song the player's
  modulo rule lands on rows by program number, which for slot 6 is not resident sample 6;
* `buildFf6BankForImport` refuses outright without one of the 77 song titles — passing the effect's title
  (`"Sound Effect 0xNN"`) returns null and the shell silently falls back to the FF7 bank.
A shell that already holds a bank for the same game may keep using it for MUSIC; the effects tab must
ask for the resident bank, or the effect opens with the right notes and the wrong samples.

`detail` names the source and the row count (`"FF6 resident SFX bank: 8 resident sound-effect row(s) …"`)
for the transport/bank label, and a null return means the ROM does not carry these rows (a foreign or
trimmed image) — the shell then keeps whatever bank it had rather than a fabricated one.

## 9. What is NOT claimed

* **No effect NAMES.** None of the three cartridges names its sound effects; rows are titled
  `Sound Effect NN` by id, which is what is actually known. A title is a claim, and this build does not
  make it.
* **The `.spc` fixtures are an oracle only, not an input.** The decode reads the cartridge; snapshots were
  used to find the resident blocks (they are what proves which ARAM pages are boot-loaded), exactly as the
  FF5 music round used them for its table.
* **FF4's two-voice rule is read from the driver, and one edge is stated.** The last table entry's
  second-voice equality check reads the word past the table; this build treats it as null. It is pinned
  only by the decode of id `0x7F`, which is listed and decodes.
* **FF5 program slots 5–7** are emitted by the effects but their resident-row identity is not established
  (§7).
* **FF6's `$E9`/`$EA` jump destinations are followed only inside the effect bank.** The flattening is
  exact for the paths measured (79 streams, 0 cycles, all reach End); a future image whose graph cycles
  would be refused with a named error rather than walked forever (depth/size bounds in
  `flattenFf6SfxStream`).
* **The FF4 `$15AD` routine's port semantics** (which port carries the id, which the variant) are read from
  the instructions; the mapping of *game* sound ids to this table's 128 entries is not traced through the
  65816 game code. The list is the driver's own table, indexed by the number the driver is given.

## 10. Files

* `core/src/codec/snes/akao_snes_import_driver.cpp` — the three banks' detection, the synthetic machine
  images, the three decode paths and the two new members in the registry. **No CMake change was needed and
  no new source file was added** (the owner files named in docs/124 W3 were enough).
* `core/include/akseq/play/akao_bank.h` + `core/src/play/snes_auto_bank.cpp` — the play-side
  `buildSnesResidentSfxBankForImport` of §8 (the Lead's edit, in the play layer where the bank builders
  live; no CMake change either).
* `tests/snes_sfx.cpp` — 2 906 checks: counts, addresses, two pinned decodes per game, every effect
  decoded, out-of-range refusals, the music-list invariance, the absent-bank image, and the per-game
  resident-SFX bank (rows, program map, first-row BRR address).
* `docs/127-snes-sound-effects.md` — this document.
