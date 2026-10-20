# 95 — PSX input: Final Fantasy Origins — FF1 (Sony SEQ+VAB) and FF2 (AKAO VERSION_3_2)

**Status of this document.** Research only; no product code was changed. Corpora:
`FF12PSF/1xx` = **Final Fantasy Origins – FF1** (36 documents: files 103–136, 901 Zidane's Theme,
902 Opening Theme (Looped)); `FF12PSF/2xx` = **Final Fantasy Origins – FF2** (27 documents: 203–229).
All numbers are from probes under `scratch/psxresearch/sonyseq/` (JSON inputs in
`scratch/psxresearch/sonyseq/out/`) or from the project's own CLI tools; the Sony SEQ/VAB format
reference and its manual citations are in **docs/100** and are not repeated here.

| Question | Answer | Evidence |
|---|---|---|
| Is FF1 Origins the Sony SEQ+VAB family? | **Yes** — `pQES` SEQ v1 + `pBAV` VAB v7, 36/36 documents, 0 desyncs. | §1, §2 |
| Is FF2 Origins AKAO? | **Yes — VERSION_3_2** (FF9 generation) at the FF9 VMAs. | §4 |
| Does FF2 already load as FF9-style input? | **Yes**: the project's `psfinfo --ff9-import` accepts **27/27** FF2 documents and refuses **36/36** FF1 documents. | §4.4 |
| Is FF1's model the same as FF5's? | Same event format and VAB semantics; **different packaging** (full 2 MB game image, self-contained per-song VAB incl. sample bodies, sparse program slots). | §1, §3, §5 |

---

## 1. FF1 Origins image model — where the playing song lives

### 1.1 The PSF is a full game image, not an overlay

All 36 FF1 documents have the same PS-X EXE shape (measured by `probe_ff1_container.py`, `probe_ff1.py`):

| Field | Value (36/36) |
|---|---|
| Compressed PSF size | 234,339 … 534,635 bytes (per song) |
| Decompressed program | 2,029,568 bytes = `0x800` header + text |
| Text VMA | `0x80010000` |
| Text size | `0x1EF000` = 2,027,520 bytes |
| Initial PC | `0x80010EE4` |
| Initial SP | `0x801FFFF0` |
| Region | `Sony Computer Entertainment Inc. for North America area` |
| Tags | `game=Final Fantasy Origins - FF1`, `artist=Nobuo Uematsu`, `copyright=Tose, Square`, `year=2002-10-31`, `psfby=Neill Corlett`, per-song `title`/`length`/`fade`/`volume` |
| `_lib` | **none** — every FF1 PSF is self-contained |

So the text is a 2 MB RAM snapshot of the game at `0x80010000..0x801FF000`. There is no per-song overlay
and no psflib. Inside it are **two VABs** in every document:

| VMA | What it is | Measured size/geometry |
|---|---|---|
| `0x8004E5F4` | **static game sound bank** + its SEQS (sound effects), identical in all 36 docs | VAB v7, 120 programs / 137 tones / 46 VAGs, declared size 263,392; table region (VAB header → end of VAG size table) = **64,032 bytes**, hash `661657ce541340ee` in **36/36** docs; its six `pQES` sequences follow at `0x8005E014`, `0x8005E06C`, `0x8005E0C4`, `0x8005E128`, `0x8005E14C`, `0x8005E244` |
| `0x80194000` (33 docs) or `0x80150000` (3 docs: 105 Opening Theme, 136 Ending Theme, 902 Opening Theme (Looped)) | **the playing song's pack**: one VAB (with its sample bodies) followed immediately by the song SEQ | per-doc geometry in §1.3; the SEQ starts exactly at `bank_vma + VAB.total_size` in **36/36** |

The pair detection is mechanical and was measured, not guessed: for every document, the high-RAM
`pBAV` whose declared `total_size` lands exactly on a `pQES` is the song pack. 36/36 documents have
exactly one such pair (`probe_ff1_container.py`: 36 `declared-total_size` pairs, 72 total including the
static bank's `tables-end` pair). No document has more than two `pBAV` magics.

### 1.2 Loader evidence — the game loads `BGM.DAT` to those two addresses

The image code and strings show the mechanism (`probe_ff1_loader.py`):

* The game's CD file list sits at `0x80010004..`: `\FF1\OPENING.PAK;1`, `\FF1\NEWGAME.PAK;1`,
  `\FF1\MAP.PAK;1`, `…`, **`\FF1\MUSIC.PAK;1` (0x800100F4)**, `\FF1\SOUND.PAK;1` (0x80010108),
  `\FF1\BGM.DAT;1` (**0x80010344**), followed by the CD API function names the game imports
  (`CdlReadS`, `CdlSeekP`, `CdlSeekL`, `CdlGetTD`, `CdlGetTN`, `CdlGetlocP/L`, `CdlSetmode`,
  `CdlSetfilter`, `CdlDemute`, `CdlMute`, `CdlReset`, `CdlPause`, `CdlStop`, …).
* The loader code at **`0x800192AC`** (same in all documents; disassembled):

```
0x800192AC  lui   $a0, 0x8001
0x800192B0  addiu $a0, $a0, 0x344      ; a0 = "\\FF1\\BGM.DAT;1"
0x800192B4  lui   $a1, 0x8019
0x800192B8  ori   $a1, $a1, 0x4000     ; a1 = 0x80194000  (bank slot A)
0x800192BC..0x800192D8  argument preparation: per-song table at 0x8007737C,
                        16-byte stride, size field +0xC shifted <<0xB, constant 0x62
0x800192F4  jal   0x80016B18           ; CD file read(filename, dest, size)
...
0x80019304  (if the song's mode word == 2)
0x80019308  lui   $a1, 0x8015
0x8001930C  ...                         ; a1 = 0x80150000  (bank slot B)
```

  So the game's own code reads `FF1\BGM.DAT` into **`0x80194000`** normally, or **`0x80150000`** when the
  per-song mode word is 2 — exactly the two addresses the 36 PSFs use. The PSF ripper preloaded that
  data and disabled the CD read; the PSF therefore contains the *loaded* state.
* The static bank is referenced from code at `0x80019B6C` / `0x80019BDC` (address `0x8004E5F4`); the
  `BGM.DAT` string is also referenced at `0x800192AC` and `0x80019B20`.

### 1.3 The playing-song pack layout (measured, 36/36)

`BGM.DAT`-style pack in high RAM:

```
bank_vma (+0x00)   pBAV VAB v7 header (32 bytes)
       +0x20       128 × 16-byte ProgAtr table (128 slots; ps = number of *valid* programs)
       +0x820      16 × 32-byte VagAtr tone records per *valid* program (packed in valid order)
       + ...       VAG size table (256 × u16), then VAG bodies
bank_vma + total_size   pQES SEQ v1 header + event stream
```

**Important FF1/FF5 difference — sparse program slots.** The valid programs are not `0..ps-1`; the
`ps` header field counts them but the program numbers can be anywhere. Example: 104 The Prelude has
`ps=4, ts=60, vs=15` and the four valid program slots are **6, 7, 8, 9** — exactly the program-change
values in its SEQ (`C0 7F` for channel 0 first, then 6/7/9/8). The tone table is packed in valid-program
order (slot 6 → tone record block 0, slot 7 → block 1, …), which is the layout VGMTrans's
`Vab::parseInstrPointers()` implements ("valid instrument pointers are not always sequentially located").
A converter that indexes tone records by program number will decode the wrong instruments. This rule was
required to decode FF1 at all; the earlier naive model produced "no tones" for exactly these documents.

The VAB **includes its sample bodies**: `total_size = tables + sum(VAG sizes)` (e.g. 104:
0x1220 tables + 148,928 bytes of VAG data = 153,568 ✓), and the SEQ follows the data. There is no shared
psflib as in FF5.

### 1.4 Per-document table (36 FF1 documents)

`bank` = VMA of the song pack; `VAB p/t/v/total` = programs (valid count) / tones / VAGs / declared size;
`slots` = number of valid program slots; `ev`/`notes`/`ticks` from our SEQ walk (one pass);
`hdrBPM` = BPM from the header tempo (often a placeholder — real tempo comes from `FF 51` events);
`tEv` = number of `FF 51` tempo events; `loop` = paired `CC99=20`→`CC99=30` span in ticks (`-` = no paired
loop); `VAGs` = number of VAG ids referenced by the song's tone tables. From `probe_ff1.py` /
`out/ff1_census.json`.

| Document | bank | VAB p/t/v/total | slots | ev | notes | ticks | hdrBPM | tEv | loop |
|---|---|---|---|---|---|---|---|---|---|
| 103 Opening Demo | 0x80194000 | 23/66/21/289520 | 23 | 2888 | 740 | 50220 | 300.0 | 8 | - |
| 104 The Prelude | 0x80194000 | 4/60/15/153568 | 4 | 2230 | 1088 | 33720 | 400.0 | 30 | 2398–33121 |
| 105 Opening Theme | **0x80150000** | 28/82/32/413808 | 28 | 4649 | 1882 | 77550 | 90.0 | 11 | - |
| 106 Corneria Castle | 0x80194000 | 16/87/13/203184 | 16 | 2095 | 832 | 46680 | 240.0 | 12 | 470–46680 |
| 107 Main Theme | 0x80194000 | 32/48/19/177536 | 32 | 5400 | 2366 | 77285 | 240.0 | 1 | 478–77281 |
| 108 Chaos' Temple | 0x80194000 | 17/56/16/169328 | 17 | 3222 | 1351 | 61921 | 240.0 | 8 | 15833–61921 |
| 109 Matoya's Cave | 0x80194000 | 17/33/15/171168 | 17 | 5573 | 2455 | 77281 | 120.0 | 1 | 478–77281 |
| 110 Town | 0x80194000 | 30/65/25/273872 | 30 | 1576 | 704 | 35041 | 255.0 | 12 | 4317–35041 |
| 111 Shop | 0x80194000 | 30/65/25/273872 | 30 | 1576 | 704 | 35041 | 255.0 | 12 | 4317–35041 |
| 112 Ship | 0x80194000 | 32/48/19/177536 | 32 | 5400 | 2366 | 77285 | 240.0 | 1 | 478–77281 |
| 113 Underwater Temple | 0x80194000 | 17/73/16/171152 | 17 | 2911 | 786 | 46561 | 240.0 | 1 | 478–46561 |
| 114 Dungeon | 0x80194000 | 17/20/13/169248 | 17 | 3034 | 1392 | 42290 | 300.0 | 1 | 50–42290 |
| 115 Menu Screen | 0x80194000 | 6/18/9/61264 | 6 | 1067 | 338 | 11575 | 300.0 | 1 | 55–11575 |
| 116 Airship | 0x80194000 | 32/48/19/177536 | 32 | 5400 | 2366 | 77285 | 240.0 | 1 | 478–77281 |
| 117 Gurgu Volcano | 0x80194000 | 17/38/16/169456 | 17 | 5112 | 2482 | 65335 | 300.0 | 1 | 50–65335 |
| 118 Floating Castle | 0x80194000 | 19/30/14/171840 | 19 | 3927 | 1676 | 54241 | 250.0 | 6 | 478–54241 |
| 119 Battle Scene | 0x80194000 | 62/96/21/187200 | 62 | 4992 | 2365 | 54781 | 300.0 | 1 | 4858–54781 |
| 120 Victory | 0x80194000 | 62/96/21/187200 | 62 | 4992 | 2365 | 54781 | 300.0 | 1 | 4858–54781 |
| 121 Dead Music | 0x80194000 | 14/82/15/231568 | 14 | 839 | 255 | 16620 | 300.0 | 8 | 55–16620 |
| 122 Save Music | 0x80194000 | 5/22/8/64464 | 5 | 118 | 23 | 4320 | 240.0 | 4 | - |
| 123 Church | 0x80194000 | 30/65/25/273872 | 30 | 1576 | 704 | 35041 | 255.0 | 12 | 4317–35041 |
| 124 Ruined Castle | 0x80194000 | 10/41/18/162384 | 10 | 2808 | 986 | 46570 | 240.0 | 6 | 478–46561 |
| 125 Lute | 0x80194000 | 7/28/7/37856 | 7 | 486 | 215 | 8165 | 250.0 | 11 | 480–8165 |
| 126 Bridge Building | 0x80194000 | 12/48/14/164736 | 12 | 713 | 330 | 15841 | 240.0 | 1 | 478–15841 |
| 127 Deep Place | 0x80194000 | 11/121/17/259504 | 11 | 391 | 76 | 12360 | 240.0 | 7 | - |
| 128 Fanfare | 0x80194000 | 7/13/8/66176 | 7 | 418 | 142 | 3780 | 112.5 | 1 | - |
| 129 Crystal Revival | 0x80194000 | 9/12/3/37744 | 9 | 415 | 158 | 11520 | 120.0 | 2 | - |
| 130 Getting an Important Item | 0x80194000 | 8/12/8/65968 | 8 | 387 | 176 | 4140 | 300.0 | 2 | - |
| 131 Inn | 0x80194000 | 30/65/25/273872 | 30 | 1576 | 704 | 35041 | 255.0 | 12 | 4317–35041 |
| 132 Inside a Boss Battle | 0x80194000 | 33/71/24/261040 | 33 | 4563 | 2180 | 50881 | 250.0 | 1 | 478–50881 |
| 133 Boss Battle A | 0x80194000 | 45/92/27/282080 | 45 | 5505 | 2608 | 65761 | 143.0 | 0 | 2390–65761 |
| 134 Boss Battle B | 0x80194000 | 43/92/23/283760 | 43 | 6359 | 2348 | 65590 | 400.0 | 1 | 290–65575 |
| 135 Last Battle | 0x80194000 | 27/61/24/275664 | 27 | 5780 | 2430 | 74881 | 120.0 | 1 | 13438–74881 |
| 136 Ending Theme | **0x80150000** | 19/65/28/406576 | 19 | 8074 | 2022 | 72540 | 300.0 | 45 | 710–72540 |
| 901 Zidane's Theme | 0x80194000 | 17/20/16/160928 | 17 | 3647 | 1714 | 56100 | 300.0 | 1 | - |
| 902 Opening Theme (Looped) | **0x80150000** | 28/82/32/413808 | 28 | 3877 | 1658 | 63180 | 92.3 | 10 | 0–63180 |

Bank sharing across documents (VAB table-region hashes): most song banks are unique, but four groups are
shared: 30/65/25 at 0x80194000 (4 documents: 110 Town, 111 Shop, 123 Church, 131 Inn), 32/48/19
(3: 107 Main Theme, 112 Ship, 116 Airship), 28/82/32 at 0x80150000 (2: 105, 902), 62/96/21
(2: 119 Battle Scene, 120 Victory). Same-bank songs are the same arrangement at different loop points or
different takes; the bank hash (64,032/… bytes) is the identity — see `out/ff1_census.json`.

Also measured: every document carries **1–3 extra `pQES` sequences** after the song SEQ (12 documents:
107, 110, 111, 112, 116, 119, 120, 123, 131, 132, 133, 134 have 1–3). They are additional sequences in
the loaded RAM after the song data (likely SE/jingle data); the song SEQ is the one at
`bank_vma+total_size`, which is the one the FF9 importer would not touch and our decode uses. Not further
identified — **open**.

---

## 2. FF1 SEQ corpus census (36 documents) and differences from FF5

Decoded with the same Sony SEQ walker as docs/100 (`probe_ff1.py`, JSON `out/ff1_census.json`).
**36/36 documents decode with zero errors and end at `FF 2F`.**

| Measure | FF1 (36 docs) | FF5 (56 docs, docs/100) |
|---|---|---|
| total events | **113,576** | 150,951 |
| note-ons (= note-offs, all `9x` vel 0) | **46,987** | 63,795 |
| ticks (sum of one-pass last tick) | 1,621,204 | 3,940,805 |
| status bytes present | `0x9x`, `0xBx`, `0xCx`, `0xEx` (incl. `0xEF`), `0xFF`; no `0x8x/Ax/Dx/F0` | same, but no `0xEF` |
| control changes | 16,586: **CC7 14,352**, CC10 2,137, CC99 60, CC6 29, **CC11 7**, **CC98 1** | 6,528: CC7 5,316, CC10 1,048, CC99 108, CC6 54, CC0 2 |
| program changes | 501 (values 0–45, 108, **127**) | 492 (0–20) |
| pitch bends | **2,245** (values 0–16383, centre 8192 ×724; uses channel 15 / `0xEF` 13×) | 16,117 |
| meta | `FF 51` **234**, `FF 2F` 36 | `FF 51` 168, `FF 2F` 56 |
| loops | 29 `CC99=20` starts / 31 `CC99=30` ends; 28 paired loops; 8 documents with no marks | 54 paired loops / 2 documents with none |
| tempo | header BPM values are mostly **placeholders 240/250/300/400 BPM** (also 90, 92.3, 112.5, 120, 143); every document has ≥1 `FF 51` tempo event (234 total) except 133 Boss Battle A (0; its header 143 BPM is the real tempo) | 47/56 songs use the header tempo; 9 songs use `FF 51` (168 events) |
| channels | all 16 used (aggregate 0–15) | all 16 |
| velocity | 1–127, broad distribution (`127:4262, 120:3055, 100:1690, 115:1209, …`) | similar but concentrated on 100/120/127 |
| header tempo field semantics | identical: µs/quarter (driver = Sony SEQ parser, docs/100 §2.5) | same |
| program slots | **sparse**: valid program numbers can be any subset of 0–127; `ts` == sum of program tone counts (2021/2021, unlike FF5's stale 43) | contiguous 0..k-1; `ts=43` stale |
| VAB samples | **inside each song's VAB** (no shared bank) | shared 39-VAG bank in psflib |
| VAB master volume | **varies per song** 48–112 | 127 in all |
| VAG count per song VAB | 3–32 | 39 shared |

Measured outliers worth converting carefully:

* **CC11 expression** — 7 events total: 3 each in 119 Battle Scene (channels 4/6/7 at tick 3, value 127)
  and 120 Victory, plus 1 in 136 Ending Theme (ch12 tick 1920, 127). This is the only expression data in
  the whole FF1 set; FF5 has none.
* **CC98** — exactly one event in the set: 108 Chaos' Temple, channel 0, tick 15835, value 0. In libsnd
  CC98 is the NRPN LSB, i.e. the first half of an NRPN VAB-attribute write; its paired CC99/CC6 context
  should be checked before conversion (a lone CC98 matters only if the driver acts on the following
  data). **Open.**
* **Program 127** — 6 events in 6 documents (104, 106, 108, 124, 126, 127), each on **channel 0**, at
  tick 0 (106: tick 10). 127 is not a valid program slot in any of those VABs. It is probably a
  reset/"no instrument" sentinel rather than an instrument; there is no separate drum program in this
  corpus. **Open** (measured: those channels then switch to a real program or stay silent).
* **Invalid program changes** — 6 events in 4 documents target program numbers that are not valid VAB
  slots and not 127: 124 Ruined Castle (programs 3, 4), 132 Inside a Boss Battle (7), 134 Boss Battle B
  (107/108), 135 Last Battle (15). They are likely silent instruments (the driver keys them with no
  articulation). Rebuild-time: map them to "no instrument" rather than guessing.
* **Notes with no matching VAB tone**: 44 / 46,987 = 0.09% across 6 documents (119, 120, 132:36, 133, 134,
  135); causes are the invalid program changes above and a handful of keys outside all tone ranges. The
  other 46,943 notes resolve through program + tone key range exactly as in FF5.
* **Loop marks need care.** Raw counts are 29 starts vs 31 ends. Three documents (107, 112, 116) have one
  `CC99=20` start and **two** `CC99=30` ends, and 125 Lute has **two starts and one end**. The paired
  table in §1.4 uses the first start→first end only; a lossless model should preserve all raw marks
  (position + value) rather than assume one loop per song, and the driver's behaviour on the unpaired
  marks is not established from the files alone. **Open.**

Tone-attribute census for the 2,021 FF1 tone records (same `VagAtr` struct as docs/100 §3):
`prior` 0 (1,427) or 15 (455) etc. (unlike FF5, where priority is always 0); `mode` 4 = reverb on (1,932)
or 0 (89); `vibW/vibT/porW/porT` all **0** (no VAB vibrato/portamento anywhere); `pbmin/pbmax`:
0:1,256, 6:471, 2:159, 4:56, 12:48, 7:18, 15:9, 1:4 — the same semitone unit as measured in docs/100 §4.4;
ADSR raw values similar in shape to FF5 (`adsr1` top 0x80FF ×1,202, `adsr2` top 0xDFEB ×212).

### 2.1 Oracle validation (PSF-SPU-Player, headless)

`probe_validate_ff1.py` builds the tick→seconds map from the header tempo + `FF 51` events, predicts the
note-on times, and matches them against the oracle's key-on transitions (50 ms window); it also recovers
the SPU upload base from the observed sample-start addresses (SSA×8) and the VAB size table:

| Song | events/notes (one pass) | oracle key-ons (7.9 s) | model time-scale vs tempo map | match | median residual | SPU base solved | VAG mapping |
|---|---|---|---|---|---|---|---|
| 103 Opening Demo | 2888/740 | 22 | 1.023 | **90.9%** (20/22) | 19.0 ms | 0x31D80 | 8/9 start addresses map to a predicted VAG; one unexplained (open) |
| 119 Battle Scene | 4992/2365 | 480 | 0.975 | **97.3%** (467/480) | 16.6 ms | 0x51980 | **14/14 exact** |
| 136 Ending Theme | 8074/2022 | 95 | 0.962 | **100%** (95/95) | 10.8 ms | 0x1040 | **9/9 exact** |

Interpretation: the FF1 event stream + tempo map + VAB tone selection reproduce what the game driver
keys on. The global time scale is within −4%/+2% of the tempo map (per song, unlike the FF5 PSF host's
uniform 0.96 factor from docs/100) — the variance is consistent with tempo events landing inside the
measured window; no single per-driver factor could be established from three songs, so the honest
statement is "the tempo map is the score's tempo; residual scale ±4% is likely the same kind of
tick-rounding as docs/100 and is not needed for conversion".

---

## 3. FF1 VAB usage summary

* Every song carries its **own VAB** (samples inside), except for four shared-bank groups (§1.4). So
  unlike FF5 there is **no game-wide shared sample bank** to reconstruct; each document is self-contained.
* Valid program slots are sparse and the tone table is packed in valid-program order (§1.3). The set of
  program numbers used by the SEQ always matches the VAB's valid slots, except for the 6 invalid changes
  and program 127 noted in §2.
* Per-song VAB master volume varies (48–112) and should be carried: it is a song-level gain that FF5
  packs do not have (FF5 always 127).
* Key splits are present (multi-tone programs with `min`/`max` ranges) exactly as in FF5.
* Sample bodies are raw PSX ADPCM with no VAG headers (the VAB stores sizes in the 256-entry table);
  each document's samples are deduplicated only inside that VAB, not across documents.

### 3.1 Per-song program/VAG usage (raw census)

`slots` = the VAB's valid program slots, `used` = program numbers the SEQ changes to, `VAGs` = VAG ids
referenced by the tone tables reachable from those programs. Ranges are inclusive. Program 127 appears as
a literal value and is not a valid slot (§2). Source: `probe_ff1.py`, `out/ff1_census.json`.

| Document | valid slots | programs used | VAGs referenced |
|---|---|---|---|
| 103 Opening Demo | 0-5,7-23 | 0-5,7-8,10,14-23 | 1-6,10-12,14-18,20-21 |
| 104 The Prelude | 6-9 | 6-9,127 | 4-15 |
| 105 Opening Theme | 0-27 | 0-4,6-15,17-27 | 1-6,10-13,15,17-23,25-32 |
| 106 Corneria Castle | 0-15 | 0-9,11-14,127 | 1-13 |
| 107 Main Theme | 0-8,12-34 | 0-1,3-4,6-8,12-15,17-18,32-33 | 1-2,4-14 |
| 108 Chaos' Temple | 1-3,5,9,13-24 | 1-3,5,9,13,15-23,127 | 1-16 |
| 109 Matoya's Cave | 0-16 | 0-3,5-9,11-16 | 1-15 |
| 110 Town | 0-29 | 0-11 | 1-9,11-19 |
| 111 Shop | 0-29 | 0-11 | 1-9,11-19 |
| 112 Ship | 0-8,12-34 | 0-1,3-4,6-8,12-15,17-18,32-33 | 1-2,4-14 |
| 113 Underwater Temple | 0,2-3,15,17-29 | 2-3,15,17-29 | 1-7,9-16 |
| 114 Dungeon | 0-16 | 0-12,14-16 | 1-13 |
| 115 Menu Screen | 0-5 | 0-5 | 3-9 |
| 116 Airship | 0-8,12-34 | 0-1,3-4,6-8,12-15,17-18,32-33 | 1-2,4-14 |
| 117 Gurgu Volcano | 0-16 | 0-16 | 1-15 |
| 118 Floating Castle | 0-18 | 1-9,11-12,16-18 | 1-14 |
| 119 Battle Scene | 0-61 | 0-3,11,22,30,37-38,40-41 | 3-6,8-12,14-21 |
| 120 Victory | 0-61 | 0-3,11,22,30,37-38,40-41 | 3-6,8-12,14-21 |
| 121 Dead Music | 0-13 | 2-3,5-6,8-13 | 1-7,12-13 |
| 122 Save Music | 0-4 | 0,2-4 | 3-8 |
| 123 Church | 0-29 | 0-11 | 1-9,11-19 |
| 124 Ruined Castle | 1-2,9,16-17,19-23 | 1-4,9,16-17,19-23,127 | 1-5,10-14,16-18 |
| 125 Lute | 0-6 | 0-3,5-6 | 1-7 |
| 126 Bridge Building | 0-11 | 0-6,8-11,127 | 1-14 |
| 127 Deep Place | 4-14 | 4-14,127 | 3,5-8,10-12,15-17 |
| 128 Fanfare | 0-6 | 0-6 | 1-8 |
| 129 Crystal Revival | 1-9 | 1-2,5-9 | 1-3 |
| 130 Getting an Important Item | 0-7 | 0-7 | 1-8 |
| 131 Inn | 0-29 | 0-11 | 1-9,11-19 |
| 132 Inside a Boss Battle | 0-3,11,13-14,20,22,25,27,29-32,34-39,50-61 | 0,2-3,7,13-14,25,27,30,32,34-36 | 3-4,9-11,13-21 |
| 133 Boss Battle A | 0-3,11,13-14,18-20,22,25,27,29-32,34-61 | 0,13-14,20,22,25,30,34-35,38-39,41-45 | 2-5,9-11,14-17,20-25 |
| 134 Boss Battle B | 0,2-3,11,13-14,18-19,22,25,27,29-32,34-61 | 0,13-14,18-19,22,25-27,30,34-35,38-40,108 | 2-3,8-11,13-22 |
| 135 Last Battle | 0-6,9-14,16-29 | 0-6,9-17,19-21,24-29 | 1-24 |
| 136 Ending Theme | 0-18 | 0-18 | 1-28 |
| 901 Zidane's Theme | 0-16 | 0-15 | 1-16 |
| 902 Opening Theme (Looped) | 0-27 | 0-4,6-13,17-27 | 1-6,10-13,15,17-23,25-32 |

Two rows are remarkable: **132/133/134** use program slots scattered up to 61 with only a subset valid, and
**134** changes to program 108 which is not valid (one of the 6 invalid changes in §2) — the game's driver
tolerates it, a converter should map it to "no instrument".

---

## 4. FF2 Origins (27 documents) — confirmed AKAO VERSION_3_2 / FF9-family

### 4.1 Container

Measured by `probe_ff2.py` (`out/ff2_akao.json`); tags: `game=Final Fantasy Origins - FF2`,
`psfby=Neill Corlett`, etc. All 27 share:

| Field | Value (27/27) |
|---|---|
| Compressed PSF | 59,160 … 344,451 bytes |
| Program / text | 1,640,448 bytes = `0x800` + text; text VMA `0x80010000`, **text size `0x190000` (1,638,400)** |
| Initial PC | **`0x80012B68`** |
| Initial SP | `0x801FFFF0` |
| Region | `Sony Computer Entertainment Inc. for North America area` |
| `_lib` | none |
| Magic | `AKAO` at **`0x80100000`** (sequence block) and **`0x80120000`** (sample collection) in **27/27** |

`docs/69-ff9-psf-and-container.md` records the same container shape for native FF9: text VMA
`0x80010000` and entry PC **`0x80012B68`** on all 108 FF9 documents, sequence at `0x80100000` and
collection at `0x80120000`, collection header with art count at `+0x1C` and sample size at `+0x14`.
FF2 matches all of these. **Difference:** FF9 text sizes vary (`0x1241E0…0x17B6E0`, 93 distinct) because
the text is trimmed to the song's data; FF2 uses a **fixed `0x190000`** image for all 27 documents, so the
FF9 equation `text = 0x110000 + 0x40 + 16*nArts + sampleSize + 0x20` does **not** hold (0/27; measured
e.g. 203 Opening: 0x110000+0x40+16·28+379,968+0x20 = 1,494,624 vs text 1,638,400). The image is padded.

### 4.2 AKAO sequence header census (measured, 27 docs)

Parsed at `0x80100000` per docs/69's geometry (`blockSize` +0x06, reverb +0x08, BCD timestamp +0x0A,
`trackMask` +0x20, `instrRel` +0x30, `drumRel` +0x34):

| Field | Measured (27 docs) |
|---|---|
| `seq_id` | 2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,20,21,22,23,24,25,26,27,28,32 |
| `blockSize` | 336 … 23,024 (all inside docs/69's `0x100..0x10000` sanity range) |
| reverb type | **4 in all 27** |
| timestamp | all zero (not BCD) |
| `trackMask` | non-zero in 27/27; popcount = **3 … 24 tracks** |
| `instrRel` | non-zero in 27/27; `seq+0x30+instrRel` inside the block |
| `drumRel` | 0 in 13 docs, non-zero inside the block in 14 docs |
| words at +0x10/+0x14 | 100–125 / 103–125 (non-zero); +0x18/+0x1C = 0; +0x36/+0x38/+0x3A = 0 |

That is the VERSION_3_2 / FF9 sequence geometry (docs/69 §verification list). The only surprise is the
**third `AKAO` magic** in 8/27 documents, inside the sequence area:
206 @0x80100800 (seq_id 103, block 0, mask 0), 207 @0x80100800 (**seq_id 6, block 3472, reverb 4,
mask 0x7FF — a complete alternate sequence header**), 208 @0x80101000 (105,0,0),
209 @0x80101000 (28,960,reverb 4, mask 0), 210 @0x80101000 (**seq_id 11, block 1480, reverb 4,
mask 0xFF — also a complete alternate header**), 212 @0x80102800 (110,0,0),
214 @0x80101000 (111,0,0), 220 @0x80100800 (119,0,0). The FF9 importer reads only the sequence at
`0x80100000` and ignores these; two of them look like real alternate sequences (ids 6 and 11) while the
others are data that happens to contain the magic. **Open**: provenance of these extras (neighbouring
song data in the 2 MB image, or a second sequence used by the game). They do not affect the 27-document
import.

### 4.3 Collection header (sample bank)

Measured at `0x80120000`: `art_count` at `+0x1C` = 1, 2, 4, 24 (22 docs), 25, 28; `sampleSize` at
`+0x14` = 25,088 … 379,968 bytes; `collection id` at `+4` = 100–130 (a game-side id, not the seq id).
The 16-byte art records start at `+0x40` and the ADPCM payload follows them — the FF9 sample-collection
layout (docs/69, docs/72). The FF9 importer's `--ff9-sample-map` is the existing tool for matching these
addresses to a PSF-SPU-Player trace (not run here; out of scope for this doc).

### 4.4 The project's own FF9 importer on these files

`build-ui/tools/psfinfo.exe --ff9-import` is a headless CLI (no GUI, no MOTW; read-only use). Results
(`probe_ff9_import.py`, full text `out/ff2_ff9_import.txt`):

* **FF2: accepted 27/27, rejected 0.** Every document decodes as VERSION_3_2 and converts to an FF9-style
  import (tracks kept, notes, programs, samples, sample bytes, loop unrolling, drum baking).
* **FF1: refused 36/36**, with
  `error: this is not an FF9 image (no AKAO sequence at 0x80100000 / collection at 0x80120000; a .minipsf whose psflib did not resolve is refused)`
  — exactly the expected separation between the two families.

Representative importer output (`--ff9-import 203 Opening.psf`):

```
ff9        : .\FF12PSF\203 Opening.psf
sequence   : 24 tracks, 1992 notes, 73.73 s at the file's tempo, reverb type 4
converted  : 24 tracks kept, 0 dropped (0 alias), 37 program(s), 28 sample(s), 379968 sample bytes
tracks     : 24 source; 0 merged into 0 channels; 0 empty dropped; merge ok
notes      : 1229 region, 0 direct-art, 763 drum; 1118 baked program changes
collection : 28 art(s) at absolute id 0..27; 0 dropped command(s), 0 conditional jump(s)
bank       : spuDest 0x2000, 379968 sample bytes, 37 articulations
  source sequence id 27 (not carried: the player reserves id 82)
  drum notes are baked as programs: 763
  baked 1118 program change(s) from key splits
  baked instrument defaults into the stream: 775 volume, 562 pan, 0 reverb, 5590 envelope event(s)
  globalised 1106 track-local program reference(s) to the shared bank program table
  song loop unrolled to one intro + two passes, then left linear
  program 0: art 21, spuStart 0x42A00, spuLoop 0x49040, unity 67, tune 0 cents
  ...
```

and per-document summary (tracks / notes / seconds / reverb / programs / samples / sample bytes as the
importer reports them):

| Document | tracks | notes | seconds | reverb | programs | samples | sample bytes |
|---|---|---|---|---|---|---|---|
| 203 Opening | 24 | 1992 | 73.73 | 4 | 37 | 28 | 379968 |
| 204 The Prelude | 4 | 1537 | 76.97 | 4 | 16 | 5 | 54464 |
| 205 Battle Scene 1 | 17 | 2705 | 79.91 | 4 | 26 | 14 | 220416 |
| 206 Revivification | 12 | 367 | 28.99 | 4 | 13 | 9 | 110336 |
| 207 Reunion | 9 | 170 | 7.14 | 4 | 16 | 14 | 209856 |
| 208 The Rebel Army | 11 | 468 | 64.51 | 4 | 17 | 14 | 209856 |
| 209 Town | 13 | 720 | 90.06 | 4 | 14 | 14 | 209856 |
| 210 Main Theme | 11 | 992 | 144.22 | 4 | 15 | 15 | 247744 |
| 211 Castle Pandemonium | 15 | 1269 | 49.30 | 4 | 23 | 15 | 238080 |
| 212 The Imperial Army | 13 | 2211 | 79.53 | 4 | 30 | 18 | 254208 |
| 213 Chocobo Theme | 8 | 323 | 13.67 | 4 | 13 | 15 | 247744 |
| 214 Magician's Tower | 8 | 1188 | 73.89 | 4 | 24 | 13 | 216128 |
| 215 Run! | 12 | 2177 | 55.95 | 4 | 27 | 15 | 230528 |
| 216 Ancient Castle | 14 | 1616 | 145.45 | 4 | 28 | 18 | 248640 |
| 217 Dungeon | 14 | 1934 | 95.89 | 4 | 20 | 18 | 254208 |
| 218 Revived Emperor | 14 | 1526 | 31.93 | 4 | 27 | 15 | 237376 |
| 219 Victory | 12 | 817 | 30.11 | 4 | 9 | 4 | 50240 |
| 220 Waltz | 8 | 700 | 32.38 | 4 | 14 | 9 | 121344 |
| 221 Temptation of the Princess | 12 | 1014 | 88.86 | 4 | 25 | 14 | 252864 |
| 222 Dead | 7 | 249 | 38.71 | 4 | 10 | 13 | 226880 |
| 223 Fanfare | 3 | 21 | 1.93 | 4 | 3 | 1 | 25088 |
| 224 Added Companion | 4 | 50 | 2.88 | 4 | 4 | 2 | 47616 |
| 225 Inn | 13 | 67 | 4.16 | 4 | 14 | 14 | 209856 |
| 226 Battle Scene A | 15 | 4401 | 119.96 | 4 | 35 | 16 | 243264 |
| 227 Battle Scene B | 14 | 3120 | 112.05 | 4 | 33 | 16 | 245248 |
| 228 Battle Scene 2 | 17 | 4402 | 113.97 | 4 | 30 | 18 | 254208 |
| 229 Finale | 20 | 4073 | 229.37 | 4 | 40 | 25 | 354368 |

### 4.5 FF2 vs native FF9 — what differs

Measured differences that matter for detection/import:

1. **Game label only** for detection: tags are `game=Final Fantasy Origins - FF2` vs `Final Fantasy 9`;
   both have the AKAO sequence at `0x80100000` and collection at `0x80120000`, so a structural FF9
   importer does not need a new parser.
2. **Fixed image size**: FF2 text is always `0x190000`; FF9 text sizes vary per song. Anything that
   derives data extents from the text size must not assume FF2's fixed size is exact (it is padded).
3. **Sequence ids** are 2–32 (and 18/27 docs have an extra `AKAO` magic in the sequence area; two of
   those parse as complete alternate sequence headers) — FF9 has 108 documents and its own id ranges.
4. **Reverb type 4** in all 27 FF2 documents. (FF9 documents vary; the importer reports whatever the
   header says.)
5. The FF9 importer's output shows the same VERSION_3_2 capabilities (drum kits, key-split program
   baking, counted loops, loop unrolling to intro+2 passes) — i.e. **FF2 is already exercising the FF9
   input path**, not a degenerate subset.
6. FF2 tags carry `length`/`fade` like FF9; the importer's reported "seconds" derive from the sequence
   tempo/loop model, which is the same code path.

No FF2-specific parsing changes were needed for the oracle/measurements here; the FF9-family geometry is
sufficient. **Inferred but strongly supported** by 27/27 importer acceptance + 27/27 structural match.

---

## 5. Input implications

**Same model as FF5?** At the **SEQ event level yes** — same 480-tpqn Sony format, same running-status
rule, same note-on/velocity-0-off, same CC set, same pitch bend encoding/range semantics, same tempo meta
event, same loop marks (with the FF1 quirks above). The FF5 parser in
`scratch/psxresearch/sonyseq/sonyseq.py` decoded FF1 with zero changes apart from the VAB program/tone
mapping.

What must be added for FF1 (not present in the FF5 set):

| FF1 feature | Consequence for the model |
|---|---|
| full 2 MB game image, song pack at `0x80194000`/`0x80150000` | locator = "VAB in high RAM whose `total_size` lands on a `pQES`"; no `_lib`, no overlay |
| self-contained VAB **with VAG bodies** | sample bodies are inline: table + VAG size table + payload; no psflib needed |
| **sparse program slots**, tone table packed in valid order | store program slot numbers; do not index tone records by program number |
| per-song VAB master volume (48–112) | carry a song-level gain (FF5 always 127) |
| CC11 (7 events), CC98 (1), program 127 (6) | expression lane; one NRPN context to inspect; a "no instrument" marker |
| loop marks: 29 starts / 31 ends, 3 docs with extra ends, 1 with extra starts | preserve raw marks; don't force one loop per song |
| tempo: header is usually a placeholder; real tempo from 234 `FF 51` events | tempo map from events (same as FF5 songs that use them) |
| FF1's own game driver (not the FF5 PSF host) | semantics are the Sony format's (docs/100); the driver implementation is the game's code — no per-song host config to recover, but also no extra effects to invent |

What must be added for FF2: **nothing format-wise** — it is VERSION_3_2 at the FF9 VMAs and the existing
FF9 importer accepts it. Detection should include the `Final Fantasy Origins - FF2` game tag or the exact
layout (entry PC `0x80012B68`, fixed `0x190000` text, AKAO at the two VMAs) if game tags are not trusted.

Conversion notes beyond docs/100's FF5 list:
* FF1 is effectively 36 independent self-contained packs; no sample-bank dedupe across songs (besides the
  shared-bank groups).
* FF1's sparse program slots mean the "program number" in the event is a *name*, not a dense index:
  resolve via the program table, not by counting valid programs.
* The 0.09% unresolved notes (invalid programs, program 127, out-of-range keys) must be handled
  explicitly (map to "no instrument" and report) rather than skipped silently.
* FF2's 27 documents can go through the existing FF9 importer unchanged; the only product-side question
  is detection/labelling, not parsing.

---

## 6. Reproduction

All commands from `C:\AI_Work\Akao_Sequencer`, Python
`C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe`; probes run
from `scratch/psxresearch/sonyseq/`. Fixtures: `FF12PSF/*.psf` (untracked). Oracle:
`C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe` (headless, no MOTW; never the
GUI). Project CLI: `build-ui\tools\psfinfo.exe` (headless).

| Command | Produces | Expected numbers |
|---|---|---|
| `python probe_ff1_container.py` | FF1 image model: text/PC, `pBAV`/`pQES` sites, pair detection, VAB hashes | 36 docs; text 0x1EF000; 2 pBAV/doc; one `declared-total_size` pair/doc |
| `python probe_ff1.py` → `out/ff1_census.json` | §1.4 table, §2 census, VAB/tone census | 113,576 events, 46,987 notes, 0 errors, 36/36 `FF 2F` |
| `python probe_ff1_loader.py` | loader disassembly + code refs to `BGM.DAT`/`0x80194000`/`0x80150000` | refs at 0x800192B4/0x80019470, string refs at 0x800192AC/0x80019B20 |
| `python probe_ff1_loader.py`-style ref scan on 105/136 | the `0x80150000` branch docs | 105/136/902 use slot B (mode word == 2 branch) |
| `python probe_validate_ff1.py` | §2.1 oracle validation | 103: 90.9%@19 ms; 119: 97.3%@16.6 ms; 136: 100%@10.8 ms; VAG maps 8/9, 14/14, 9/9 |
| `python probe_ff2.py` → `out/ff2_akao.json` | §4.1–4.3 AKAO geometry | 27 docs; AKAO 27/27 at both VMAs; reverb 4; 3–24 tracks; 1–28 arts |
| `python probe_ff9_import.py` → `out/ff2_ff9_import.txt` | §4.4 importer report + FF1 refusal | FF2 27/27 accepted; FF1 36/36 refused |
| `psfinfo.exe <file>` | container inspection (PS-X EXE/tags/flattened image) | FF1: text 0x1EF000, PC 0x80010EE4; FF2: text 0x190000, PC 0x80012B68 |
| `psf_spu_trace.exe "<song>.psf" out.jsonl 8` | oracle trace for validation | run from `scratch/psxresearch/sonyseq/player/ff1/` (FF1 PSFs are self-contained) |

---

## 7. Status against the request

**Measured:**
* FF1 image model for all 36 documents: fixed 2 MB PS-X EXE image (`text 0x1EF000`, PC `0x80010EE4`), no
  `_lib`, two VABs per image (static sound bank at `0x8004E5F4`, identical 36/36; song pack at
  `0x80194000` in 33 and `0x80150000` in 3, with SEQ exactly at `bank+total_size`), loader code that
  reads `FF1\BGM.DAT;1` into exactly those two addresses (dest branch on a per-song mode word), full
  per-document table (§1.4).
* FF1 SEQ census over 36 songs: 113,576 events, 46,987 notes, 0 decode errors, status/CC/meta/velocity/
  pitch-bend/tone-field distributions, tempo-event map, loop-mark quirks, sparse program slots and the
  VGMTrans-valid-order tone mapping, 44 unresolved notes and 6 invalid program changes enumerated.
* FF1 oracle validation on 3 songs: 90.9%/97.3%/100% note-onset match at 11–19 ms median residual; VAG
  sample-start mapping exact on 2/3 songs (one address unexplained on 103).
* FF2: 27/27 AKAO VERSION_3_2 at the FF9 VMAs with FF9 container geometry (text VMA/entry PC match
  docs/69; sequence block/collection fields all in range; reverb 4; 3–24 tracks; 1–28 arts, 25 KB–380 KB
  samples); the project's own FF9 importer accepts 27/27 and reports per-song tracks/notes/programs/
  samples/bytes (§4.4); FF1 is refused 36/36.

**Inferred:**
* The static 0x8004E5F4 VAB + its six SEQS is the game's own SE/SFX bank (identical in every document,
  referenced by code), and the high-RAM VAB+SEQ is the playing song's `BGM.DAT` pack;
* FF1's driver semantics are the Sony SEQ/VAB format as documented in docs/100 (the driver is the game's
  own code; we did not disassemble its event loop);
* FF2 PSFs are the FF9-family runtime images with a fixed padded text size.

**Open (named, not guessed):**
* the extra `AKAO` structures in 8/27 FF2 documents (two parse as complete alternate sequence headers;
  provenance unknown; ignored by the FF9 importer);
* the 1–3 extra `pQES` sequences after the FF1 song SEQ (likely SE/jingle data);
* the meaning of program 127 in FF1 and of the lone CC98 event in 108 Chaos' Temple;
* the unpaired FF1 loop marks (three extra `CC99=30` ends, one extra start) and how the game driver treats
  them;
* why 103 Opening Demo has one oracle sample-start address that does not map through the VAB size table
  (8/9 addresses map; the other two songs are exact) — possibly a sample uploaded from elsewhere or an
  extra articulation path;
* the per-song time-scale residuals (−3.8% … +2.3%) for FF1 vs the tempo map; likely the same
  tick-rounding family as docs/100's 0.96, but not established from three traces.
