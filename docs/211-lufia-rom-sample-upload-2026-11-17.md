# Lufia 1 ROM route: the sample upload filled ARAM before the drum kit

**The user's report (2026-11-17):** *"apparently lufia's crash cymbals aren't playing ... in Journey's End,
played in chipsynth SFC the SC shows sample number 36, I don't even see the sample in our load. It's in Track 7.
The notes are missing in our interpretation, it's like the crash cymbal doesn't exist, even its notes."*

## 1. What was measured

The song in that session is opened from the **cartridge** (title `[Lufia & the Fortress of Doom (USA)]
Journey's End`), i.e. `buildLufiaSpcFromRom` → `openSpcBytes` → `buildLufiaSpcBankForImport`. Comparing that
route with the matching `.spc` snapshot (`Lufia1SNES/35 Journey's End.spc`, ROM index 12 "ENDING") showed the
bank losing samples:

| route | bank | kit rows with no row |
|---|---|---|
| snapshot `.spc` | 48 rows, 84720 bytes | none (11/11) |
| ROM image, before | 39 rows, 76080 bytes | **2** (notes 49 and 55, both SRCN 54) |

The kit table itself was the same (11 entries, note 36 → SRCN 48). The ROM image's DIR simply had no sample for
SRCN 54, and programs 54/56..61 were missing too.

## 2. Root cause: the upload order exhausts the 64 KiB ARAM

`buildLufiaSpcFromRom` loaded the cartridge's 64-entry sample table **in slot order** into ARAM from `$6200`.
Summed from the ROM table (`$048000`, 3-byte entries), the cursor reaches `$FF71` by slot 53; slot 54 (SRCN 54,
the kit's kick/snare sample) needs 2286 more bytes and was silently skipped, and so were 56..61. The DIR entries
for those slots stayed invalid, so the bank skipped them and the kit's first two entries mapped to -1.

**The actual game does not upload in slot order.** Measured on all 35 Lufia 1 snapshots, the DIR is identical:

| slot | address |
|---|---|
| 0 | `$6200` |
| 15 | `$A04A` |
| 48 | `$A052` |
| 63 | `$E7E4` |

and the sizes are byte-exact: slots 0..15 occupy 15954 bytes, slots 48..63 occupy 18330 (total 34284). So the
game uploads **its music bank as 0..15 then 48..63**, and leaves 16..47 to the SFX/resident engine (those DIR
entries alias the `$E7EC+` region in a snapshot). The music bank is global across songs — the same addresses in
every snapshot — which is what makes this reconstructible from the cartridge.

## 3. Fix

`buildLufiaSpcFromRom` (Lufia 1 branch) now:

1. copies the 64 instrument-table entries (ADSR/tuning) as before;
2. decodes a preliminary image (driver + song, DIR all `$FFFF`) with the **same decoder the session uses** and
   collects the SRCNs the song actually references — every `$F7` program operand and every kit entry's SRCN —
   plus the boot default 0;
3. uploads in priority order: **the song's referenced SRCNs, then the game's music bank 0..15 and 48..63, then
   16..47 if they fit**;
4. leaves DIR `$FFFF` for a slot that cannot fit. A missing sample is now a named absence, never a stale pointer
   into another sample.

## 4. Verification

* `scratch/lufia-bends/rom_all_songs.exe` over the cartridge: **37/37 songs, 0 with a missing instrument** —
  every `$F7` program the sequence selects and every kit row maps, including Journey's End.
* Journey's End ROM bank: 43 rows, **11/11 kit rows**, note 36's row is SRCN 48 (the crash sample), programs
  17/18/21 (its melodic instruments) all mapped. Before the fix the same measurement reported 39 rows and
  kit rows 0/1 `-1`.
* New pin in `tests/lufia_spc.cpp`: *"the ROM sample upload keeps the kit (11/11 rows, note 36 -> SRCN 48,
  every referenced program mapped)"*. It fails on the old loader (measured: `kit rows with no row: 0 1`,
  programs 54/56..61 absent).
* The snapshot route is untouched (`lufia_spc` PASS over 35 L1 + 63 L2 snapshots, `lufia_lanes_audit` PASS).
* Named: on the ROM route a sample the SONG does not select may now be absent from its bank (e.g. Journey's End
  has no rows for 22..26). That is the ARAM budget the hardware has too; the priority list is what guarantees
  audible instruments, and the corpus check above is the gate for it.

**Files:** `core/src/codec/snes/lufia_rom.cpp`, `tests/lufia_spc.cpp`, this document.
