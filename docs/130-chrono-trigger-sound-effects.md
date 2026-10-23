# 130 — Chrono Trigger (SNES) sound effects: the V4-CT effect bank

**Status: implemented and verified (2026-10-22).** The defect this document closes, reported by the
user: `akseq-qt.exe --rom "CTSNES/Chrono Trigger (USA).sfc" --snes-sfx 0` printed

```
SNES sound effect row 0 is out of range (0 rows)
```

— the Chrono Trigger cartridge listed its **95 songs and 0 effects**. FF4/FF5/FF6 got their effect
tabs in docs/127; Chrono Trigger is a *variant* of FF6's AKAO SNES V4 driver (`V4-CT`, docs/94), so its
effects had to be found on their own bank and through their own command meanings.

This document is the evidence: where the bank is in the cartridge, how its two-word pointers and its
command streams work, how many effects there are and why, how each decodes, what the pack's names and
`[LOOPS]` markers agree with, and what is deliberately not claimed. The test that pins every number is
`tests/snes_sfx.cpp` (`ctest -R ^snes_sfx$`); the probes that produced the numbers are in
`scratch/ctsfx/detect/` (`probe_a_table_streams.py`, `probe_b_flatten_loops.py`,
`probe_c_ids_67_80.py`, `probe_d_live_cursors.py`, `probe_e_programs.py`) plus the Lead's
`scratch/ctsfx/probe1..11.py`.

Fixtures: `CTSNES/Chrono Trigger (USA).sfc` (4 MiB, gitignored) and the 183-capture oracle pack
`I:\Music Work\SPC\CTSoundFX` (a 2005 Chrono Compendium release; §6).

---

## 1. Where the bank is (measured, and resident in every capture)

The SNES C PU cannot read the cartridge; a sound-effect bank is copied into ARAM at boot and is
therefore byte-identical in every `.spc` capture. That is what locates it, exactly as it did for
FF4/FF5/FF6 (docs/127 §1):

| what | ARAM | ROM file offset | size |
|---|---|---|---|
| effect table: 256 × two little-endian u16 (voice-0 stream, voice-1 stream or 0) | `$2F00` | **`0x07430B`** | `0x400` |
| effect streams (the command streams the pointers name) | `$3300`–`$46FF` | **`0x07470B`** | `0x1400` |
| the whole resident effect block (table + streams) | `$2F00`–`$46FF` | `0x07430B` | **`0x1800`** |
| resident SFX samples (9 BRR streams, DIR slots 0–8) | `$4700`–`$48FF` | **`0x740B6`** | walked to END |
| V4-CT driver image | `$0200` | **`0x0724C5`** | window `$0200`–`$1E00` (`0x1C00`) |
| CT command-length table (60 bytes) | `$15CC` | **`0x73891`** | 60 |
| note ladder / pitch table | `$1DB3` / `$1D6D` | `0x74078` / `0x74032` | docs/94 §2.1 |

Evidence:
* The table page and the whole stream area in a live capture are byte-identical to the ROM
  (`probe_a_table_streams.py`: `aram[$2F00:$3300] == rom[0x7430B:0x7470B]` and
  `aram[$3300:$4700] == rom[0x7470B:0x74B0B]`, both `True` on `41.spc`).
* The driver base is the one docs/94 measured: the note ladder's position (`+$1BB3`) and the
  command/pitch tables' content pin it; `probeFf6Rom` reports `driverRomBase == 0x0724C5`,
  `Ff6Variant::ChronoTrigger`. All three static tables were re-read from the ROM at
  driver+`$1BB3`/`$1B6D`/`$13CC` and match the documented values (`probe_a_table_streams.py`).
* The resident sample block at ROM `0x740B6` (9 samples, DIR slots 0–8, END-block LOOP bits and
  loop offsets) is what the effects' programs resolve against; the bank rows and the loop policy are
  docs/131's subject (`buildSnesResidentSfxBankForImport`'s `ff6`/CT branch).

## 2. The streams: CT's own command widths and End set

The effect stream format is the V4 driver's, with CT's four changed commands (docs/94 §2.2). The walk
must use **CT's 60-byte command-length table** (ROM `0x73891`), not FF6's:

* commands start at **`$C4`** — derived, not transcribed: the table is 60 bytes and covers `$C4..$FF`
  (`0x100 - 60 = 0xC4`), and everything below is a one-byte note;
* **the End set is `{ $EB, $EC, $ED, $EE, $EF, $FE, $FF }`.** It is FF6's set **minus `$FD`**, because
  CT's `$FD` is `VolumeAlt` (one operand, docs/94 §2.2), not an End. Reusing FF6's set would terminate
  a stream one operand byte early;
* CT's `$F9` (`CpuControlledSetValue`, 1), `$FA` (`CpuControlledJumpV2`, 3), `$FB` (`PercussionOn`),
  `$FC` (`PercussionOff`) widths all come from the same table. MEASURED over every effect stream: **0
  occurrences** of `$F9`/`$FA`/`$FB`/`$FC`/`$FD` — effect streams do not use those commands at all;
* `$E9`/`$EA` (`JumpToSfxLo/Hi`) **are** used: `E9 n` continues at `word[$2F00 + 4n]` and `EA n` at
  `word[$2F00 + 4n + 2]`, i.e. the destination is the effect table itself; a null destination ends
  the voice. The music decoder treats `$E9`/`$EA` as a no-op, so each effect's streams are
  **flattened** before decoding (the FF6 technique, docs/127 §2): follow the jump and append the
  target's bytes, with depth/size bounds and a refusal on a cycle.

**Walk census** (`probe_a_table_streams.py`, `probe_b_flatten_loops.py`): **183 rows, 353 streams,
353/353 terminate, 0 desyncs**, longest flattened stream **88 bytes**. A wrong first-command constant
or a wrong End set desynchronises the whole walk (that was the FF6-table defect docs/94 records), so
the 0-desync result is the evidence that both are CT's.

**The jump graph.** 41 rows / 75 jump sites use `$E9`/`$EA`. Distinct destinations: 5 —

| jump | destination | sites |
|---|---|---|
| `E9 n=FE` | `$46EC` (table[0xFE].first) | 61 |
| `EA n=FE` | `$46F0` (table[0xFE].second) | 7 |
| `E9 n=C4` | `$4244` (table[0xC4].first) | 3 |
| `EA n=C4` | `$424E` (table[0xC4].second) | 3 |
| `EA n=AB` | `$3EFF` | 1 |

The `$46EC` stream is the shared sustain tail — from the ROM: `E2 00 A8 E3 E2 00 00 E3 FF` (open an
infinite `$E2` loop, one note, close it, repeat, then End). No cycle exists in the measured graph, so
flattening is exact; that every jumping effect reaches an End with `depth <= 8` is the measurement the
implementation's bounds turn into a refusal for any future image that cycles.

## 3. How many effects, and the two rows a first-word test loses

**183 rows.** A row is playable when EITHER of its two pointer words names a stream in
`$3300`–`$46FF`; the driver starts the voice(s) that exist. MEASURED on the cartridge:

* 181 rows have a non-null **first** word (all 181 inside the stream area);
* **0x67 and 0x80 have a null FIRST word and a valid SECOND word** — `table[0x67] = (0x0000, 0x37B6)`,
  `table[0x80] = (0x0000, 0x3A76)` — and both second streams walk to an End (7 and 32 flattened
  bytes);
* every non-zero word (355 of them) lands inside the stream area; the ids with any valid word are
  **exactly the 183 `.spc` files the oracle pack ships** (183 ids, no extras, none missing).

**The captures prove 0x67/0x80 play** (`probe_c_ids_67_80.py`, `probe_d_live_cursors.py`). A live
effect capture holds the driver's cursors in the SPC direct page: dp `$8E` = the effect id, dp
`$1E/$20` = the two voices' cursors (HANDOFF §A). In `67.spc`: dp `$8E = 0x67` and dp `$20 = $37BB`
= `$37B6 + 5` — five bytes into *the second word's stream* — while dp `$1E = $331C` is the driver's
idle cursor. In `80.spc`: dp `$8E = 0x80`, dp `$20 = $3A85` = `$3A76 + 15`. The game's `soundfx.txt`
names them "Invalid password entry" and "Rooster". They are effects, not song-context captures.

**Consequence for the count prose:** "181 effect-table entries" is a **first-word filter**, not the
format's rule. The listed, playable count is **183**; 0x67/0x80 are the two second-voice-only rows.
Their table entry's first word is null and the decode states that (a diagnostic), but the sound is the
same: the one stream that exists becomes the effect's first track.

## 4. The loop cross-check against the pack's `[LOOPS]` markers

CT's loops are the V4 counted loops: `$E2 LoopStart count` … `$E3 LoopEnd`, and **count 0 is the
driver's infinite loop** (the V4 law docs/50 uses elsewhere; CT's effects contain no `$F6 Goto`).
After `$E9`/`$EA` flattening:

* **53 rows** carry an infinite `$E2 00`;
* the pack's `[LOOPS]` set is **51 ids**, and **all 51 are in the 53** — no `[LOOPS]` effect lacks an
  infinite loop;
* the two extras are **0xE3 ("Lavos 2nd form defeated") and 0xF4 ("Unknown - NOT USED IN EVENTS")**.
  Both are rows the pack does not mark as sustaining; both are "not used in events" entries whose
  streams open an infinite loop anyway. They are documented rather than explained away: the pack's
  marker is a listening claim, the stream is the bytes, and the bytes say loop;
* **30 other rows** have only *finite* `$E2 nn` loops (repeated figures), and none of them is
  `[LOOPS]` — the decode expands those and they end, so they do not sustain.

**This 51-of-51 containment is the cross-check that the id → table → name mapping is right.** A shifted
table base, a wrong id stride, or a name table generated from the wrong file would break it.

## 5. How a headerless effect is decoded: a synthesised V4-CT machine state

An effect has no V4 song header; the driver is handed a table pointer by the game. So the decode
assembles the ARAM the driver would be in and hands it to the **existing** V4-CT decoder, exactly as
FF6's effect path does (docs/127 §5):

1. the real CT driver image, ROM `0x0724C5` → ARAM `$0200` (`0x1C00` bytes: the driver window through
   the last static table);
2. the real resident effect block, ROM `0x07430B` → ARAM `$2F00` (`0x1800` bytes);
3. each voice's stream **flattened** (jumps resolved through the copied table) into a scratch pool at
   ARAM `$4A00`;
4. a V4 header at ARAM `$2000` with **D = `$2024`** (CT's own song track region, `kCtSongAramBase`)
   and **E = `$5C24`**, whose eight track pointers name the flattened voices (unused voices are E,
   this format's NULL); the header's second pointer set is mirrored as the cartridge does;
5. `decodeFf6AramSongToFf7(aram, …)` — the normal V4 snapshot decode. Its probe recognizes CT's
   rearranged driver (ladder + command table + pitch table at CT's offsets, and the `e8 24 8d 20 9a
   00` song-init immediate), so the walk uses CT's command widths and meanings and the CT tempo law.

**A VOICE STARTS ON SAMPLE SLOT 2, AND THAT IS A DECODE INPUT.** The driver's sound-effect start
leaves each voice's SRCN at 2; a stream only changes it with `$DC`. So an effect that never sends
`$DC` plays slot 2 on hardware — MEASURED from the Mesen traces (`scratch/ctsfx/mcp/evidence`): effect
`0x4B` voice 0 has no `$DC` and reads SRCN 2, and `0xFE` reads SRCN 2; a `$DC`-carrying effect keeps
its own slot. The decoder therefore carries an `initialProgram` (`Ff6DecodeOptions`, default **0 = no
override**, so every music decode is byte-identical), the converter emits it as the track's first
`0xA1 ProgramChange`, and only `ctDecodeRomSoundEffect` passes **2**. Without it the decoded track had
no program at all and the bank's slot 0 played — the user's *"Cursor Selection (0x00) sounds an octave-
plus low"* (`0x00` is one of the no-`$DC` rows). The test pins: `0x4B` programs `[2]` and `[2,6]`,
`0xFE` `[2]`/`[2]`, `0x00` `[2]`; `0x41` still keeps its explicit `$DC 4`/`$DC 3` after the initial 2;
and CT music song 24 keeps its 8 tracks / 820 note events with no track starting on a spurious
`0xA1 2`.

The result is an `akao::Sequence`, the same D3 contract FF4/FF5/FF6 effects return (docs/124 §124.1 D3):
tracks, events, note counts, a loop when the stream says one.

**Pinned decodes** (`tests/snes_sfx.cpp`, all from the shipped decoder):

| effect | title (pack) | tracks | source note events | loops |
|---|---|---|---|---|
| `0x00` | Cursor selection | 1 | 1 | no |
| `0x05` | Activating portal | 2 | 2 | no |
| `0x41` | Wind | 2 | 2 | **yes** |
| `0x67` | Invalid password entry (second-voice-only) | 1 | 2 | no |

**Every listed effect decodes**: 183/183, **353 tracks, 887 source note events**, 53 of them looping.
The address a row shows is the first stream's **real ROM file offset** (effect `0x00` → ROM
`0x07470B`; `0x67` → `0x074BC1`; `0x80` → `0x074E81`), and `length` is the flattened (executed)
extent.

## 6. The names: a documented research claim

The cartridge names none of its sound effects. The names in
`core/include/akseq/codec/snes/ct_sfx_names_generated.h` are the **Chrono Compendium pack's** —
*"CHRONO TRIGGER SOUND EFFECTS PACK, Compiled by Dirtie, named by JLukas, Released through the Chrono
Compendium, http://www.chronocompendium.com"* (v1, 11/7/05; v1.01, 12/8/05) — and are research, not
cartridge data. The generator is `tools/make_ct_sfx_names.py` (provenance-stamped; hard-fails on any
count or id drift). The pack's editorial markers are baked as facts, never printed as titles:

| marker | count | baked as |
|---|---|---|
| `[LOOPS]` | 51 | `loops` (and the decode measures the loop itself, §4) |
| `- NOT USED IN EVENTS` | 9 | `notInEvents` |
| `- REQUIRES SONG n` | 2 (`0x45`→11, `0x7E`→17) | `requiresSong` |

Titles fall back to `Sound Effect XX` when a name is empty (an id outside the pack's list). The join
is id-keyed; the pack's 183 files are exactly the 183 listed ids, which is what makes the same id mean
the same effect on both sides.

## 7. What the resident bank cannot sound faithfully — stated by the decode

A CT effect's `$DC ProgramChange` operand **is the S-DSP SRC slot** (docs/94 §2.5). The cartridge's
boot-resident SFX samples are DIR slots **0–8** (9 samples, docs/131). MEASURED over the 183 rows:

* **167 rows** select only resident slots 0–8 — they are fully served by the resident-SFX bank;
* **16 rows** select at least one slot outside that set: `01` (16), `45` (32), `67` (16), `7E` (38),
  `86` (1, 16), `9E` (3, 16), `9F` (16), `AD` (16), `B4` (4, 33, 34), `D6` (16), `E0` (5, 16),
  `E1` (16), `E2` (16, 32), `E3` (16, 32), `E4` (32), `F4` (33);
* **33 rows** send no `$DC` at all: their voices carry the driver's initial SRCN 2 (§5's initial-program
  law), not the bank's default slot.

**Program 16 is NOT a gap: it is the driver's PWM pulse.** DIR slot 16 is the pulse-width-modulated square
wave the driver rewrites every frame (docs/94 §6), and the resident-SFX bank synthesises its row from the
cartridge's 45-byte template at ROM `0x74087` — the same `appendCtPwmPulseRow` row the CT music slot banks
append (docs/131 §6), mapped as `programMap[16]`. So the 9 rows that name *only* 16 (`01`, `67`, `9E`, `9F`,
`AD`, `D6`, `86`, `E0`, `E1`) are fully served and carry no caveat; what remains a genuine gap is the
per-song sample slots **32/33/34/38** — the game's music loader uploads those with the current song, so the
resident bank cannot carry them: **7 rows** (`45`, `7E`, `B4`, `E2`, `E3`, `E4`, `F4`). The decode adds a
diagnostic naming them: *"program(s) 32 select per-song sample slots the cartridge does not hold resident
(not DIR slots 0..8 and not the slot-16 PWM pulse), so the resident-SFX bank cannot carry them: the game
loads those samples with the current song (docs/130 section 5, docs/131 section 6)"*. The cartridge context
matters: the pack's two `REQUIRES SONG` ids are `0x45` and `0x7E`, and both are in that set — the pack's
marker and the measured program list agree.

**Similarly not claimed:** the synthetic ARAM carries no per-slot tuning/envelope pages (those are
runtime state, docs/94 §2.5), so an effect decode carries the sequence — notes, commands, loop — and
the bank supplies the timbre. `$FA CpuControlledJumpV2` is not followed (its branch depends on a value
the game CPU writes; docs/94 §2.2 says the same), and it occurs 0 times in effect streams anyway.

## 8. What is NOT claimed

* **No sample fidelity for the 7 per-song-sample rows** (programs 32/33/34/38) — stated by the decode
  (§7), not hidden. Program 16 is served by the synthesised PWM row (docs/131 §6). Mesen-based
  per-effect playback verification lands in docs/132 after this document was written.
* **No per-slot tuning/envelope state** for an effect decode (§7).
* **The names are the pack's** (§6), not the cartridge's, and the three editorial markers are the
  pack's claims; only `[LOOPS]` is independently checkable, and it is checked (§4).
* **Only this dump's bank addresses are claimed.** The table is accepted only when every non-zero word
  lands inside `$3300–$46FF`; a revision whose effect block moved answers "no effects detected" rather
  than walking whatever is at those offsets (pinned by the test's moved-table image).
* **No claim about the game's sound-id → table-id mapping beyond the table itself.** `soundfx.txt` and
  the captures agree for all 183 files (dp `$8E` = the file id in the matching captures), which is the
  mapping used; ids the game's event code passes are outside this document.

## 9. Verification

* `tests/snes_sfx.cpp` CT section: variant detection (`Ff6Variant::ChronoTrigger`,
  `driverRomBase == 0x0724C5`), 95-song music list unchanged before/after, **183 listed / 183
  verified**, 51 `[LOOPS]` ⊂ 53 infinite loops with the 0xE3/0xF4 extras named, 353 tracks / 887
  note events, the four pinned decodes above, the 0x67/0x80 second-voice rows (address, byte count,
  diagnostic), 7 per-song-slot caveats (and 0xE0's/0x80's absence of one — program 16 is served by the
  synthesised PWM row), second-voice-only
  diagnostic, out-of-range refusals, zeroed-table and moved-word refusals, and the FF4/FF5/FF6 pins
  unchanged. Measured: **snes_sfx PASS (5114 checks)**.
* Command: `pwsh -NoProfile -File tools\devbuild.ps1 -Target snes_sfx` then
  `pwsh -NoProfile -File tools\devbuild.ps1 -TestOnly -Test "^snes_sfx$"`.
* Fixtures absent → the test SKIPs (exit 3), never passes.

## 10. Files

* `core/src/codec/snes/akao_snes_import_driver.cpp` — the V4-CT effect bank: `ctSoundEffects`
  (table validation, 183 rows, non-null-word voices, flattening, titles, non-resident programs),
  `ctDecodeRomSoundEffect` (the synthesised ARAM and the existing V4-CT ARAM decode), and the
  variant branches inside `ff6SoundEffects` / `ff6DecodeRomSoundEffect`. `SnesSfxEffect` gained
  `title`, `nonResidentPrograms` and `secondWordOnly`; `sfxSongsToImport` uses a driver title when one
  exists.
* `core/include/akseq/codec/snes/akao_snes_import_driver.h` — the contract note that a variant is not
  a driver: the `ff6` entry answers a CT image's effects and the variant decides the bank/layout.
* `core/include/akseq/codec/snes/ct_sfx_names_generated.h` — the 183 names, generated and
  provenance-stamped.
* `tools/make_ct_sfx_names.py` — the generator (committed; fixtures gitignored).
* `tests/snes_sfx.cpp` — the CT section and the repaired resident-bank pins (base rows by
  `octaveCopyOf < 0`, the hardware loop split, the octave copies with the builder's program cap).
* `docs/130-chrono-trigger-sound-effects.md` — this document.
