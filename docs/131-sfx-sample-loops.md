# 131 — Sound-effect sample loops: the measured resident sets, the hardware rule, and Chrono Trigger's resident SFX bank

The user's report was *"some sound effect samples are not being looped correctly in FF5/6/CT"*. This round
audits every resident sound-effect sample of the four SNES AKAO games against the hardware data, fixes the
loop decision, and builds Chrono Trigger's resident SFX bank from the game's own sound-effect oracle.

The one-line answer: **a resident SFX row loops exactly when its END-flagged BRR block carries the LOOP bit,
and it loops to the DIR entry's loop word — which may equal the sample start.** The old rule
(`loopOffset != 0`) turned every loop-at-start row into a one-shot, and the two games' sample *libraries* had
their own instrument-level one-shot policy that the effects bank must not inherit. Measured result: FF5
changed 6 base rows, FF6 changed 5, CT gained its 9 rows, FF4 gained a real 7th row that a length-walk cap had
silently dropped.

## 1. The defect and the rule

A resident SFX row is one boot-loaded sample in an S-DSP directory slot. Two different facts decide what the
hardware does, and they were being conflated:

* **the end block's LOOP bit** (BRR header bit 1 of the block carrying the END flag) says whether the voice
  repeats for ever. `decodeBrr` already reads it correctly (`BrrStream::looped`), and the S-DSP reads nothing
  else for this decision.
* **the DIR entry's second word** is WHERE it repeats. When that word equals the start address the loop offset
  is 0, and that is a *whole-sample loop*, not a missing loop point: the DSP latches a loop-start on block 0
  and repeats the whole row. The PSX-side transcoder represents it correctly — `keepLoopStart = true` and
  `sourceLoop = 0` put the encoded Loop-Start flag on block 0 and End|Repeat on the last block.

The old builder in `core/src/play/snes_auto_bank.cpp` computed `row.looped = loopOffset != 0` per game and then
`isLooped = row.looped && decoded.looped`, and it explicitly replaced a 0 loop start with a *chosen* later
start (`chooseUnrecordedLoopStart`). That rule is why loop-at-start rows played once.

The new rule is one line of hardware data:

```cpp
bool isLooped = decoded.looped;          // the END block's LOOP bit, exactly as the S-DSP reads it
std::size_t sourceLoop = isLooped ? (row.loopOffset / 9u) * 16u : 0u;  // 0 is VALID
// chooseUnrecordedLoopStart() is reached only when the DIR loop cannot be a block start inside the stream.
```

## 2. The oracle, and `tools/make_ct_sfx_samples.py`

`I:\Music Work\SPC\CTSoundFX` is the Chrono Trigger sound-effects pack compiled by Dirtie and named by
JLukas (Chrono Compendium, 2005): **183 `.spc` captures plus `soundfx.txt`**. The committed generator
`tools/make_ct_sfx_samples.py` (stdlib only, rerunnable, provenance-stamped) reads all of it and the cartridge
`CTSNES/Chrono Trigger (USA).sfc`, and **hard-fails on census drift** — every number below is an assertion, not
a printed observation.

What it measures:

* every capture's ARAM, its DSP register file (`$5D` = the DIR page) and the DIR entries 0..8;
* each slot's BRR stream walked from its DIR start to the first END-flagged block, its END header and bits,
  its sha1 and its content match in the ROM (each payload must occur at **exactly one** ROM address);
* the cartridge's resident block at ROM `0x0740B6` (513 bytes, 57 whole BRR blocks), walked in order and
  compared byte for byte with the nine oracle rows;
* the effect table at ROM `0x07430B` (256 entries of two LE `u16`) and the streams at ROM `0x07470B`
  (ARAM `$3300`): every stream walked with the cartridge's own CT command widths (ROM `0x73891`, 60 bytes),
  following `$E9`/`$EA` `JumpToSfx` destinations through the same table, collecting `$DC` program operands
  ("which DIR slot does this effect select") and `$E2` loop counts (0 = infinite);
* `soundfx.txt`'s names and `[LOOPS]` markers, used only as an independent cross-check.

Run it with the fixture paths (env overrides `AKSEQ_CT_SFX_ORACLE`, `AKSEQ_CT_ROM`):

```
python tools/make_ct_sfx_samples.py
```

It writes `core/include/akseq/codec/snes/ct_sfx_samples_generated.h` and prints the report. The header carries
a `GENERATED-PROVENANCE` digest line consumed by `tools/check_generated_provenance.py`.

## 3. The measured hardware tables

### 3.1 Chrono Trigger — the nine resident SFX samples (all 183 captures agree)

DIR page `$1E00` and slots 0-8 identical in every capture. Every END block is END=1 LOOP=1.

| slot | ARAM start | DIR loop | loop off | length | blocks | END hdr | ROM | sha1 | effects using it | sustained users |
|---|---|---|---|---|---|---|---|---|---|---|
| 0 | `$4700` | `$4700` | **0** | 36 | 4 | `0x8B` | `0x0740B6` | `dca1f2f4` | 17 | `50 5E 71 BE BF` |
| 1 | `$4724` | `$473F` | 27 | 90 | 10 | `0x8B` | `0x0740DA` | `b68df814` | 23 | `41 42 50 5D 86 92 AF C3 CB CE D1 D9 DA` |
| 2 | `$477E` | `$4799` | 27 | 45 | 5 | `0x9B` | `0x074134` | `cdd091d3` | 3 | `85 92` |
| 3 | `$47AB` | `$47C6` | 27 | 63 | 7 | `0x7B` | `0x074161` | `b498c058` | 28 | `41 5E 62 64 69 71 75 A0 A1 A7` |
| 4 | `$47EA` | `$4805` | 27 | 45 | 5 | `0xBB` | `0x0741A0` | `a64e6372` | 47 | `41 46 47 69 92 A2 B4 BB BE C0 CF D0 D8 D9 DB` |
| 5 | `$4817` | `$4817` | **0** | 18 | 2 | `0x97` | `0x0741CD` | `598d6641` | 19 | `6C 88 BB C0 C3 E0` |
| 6 | `$4829` | `$4844` | 27 | 45 | 5 | `0x9B` | `0x0741DF` | `0ae82337` | 22 | `4B 58 62 A0 A1 A2 BF D2 D8` |
| 7 | `$4856` | `$4871` | 27 | 90 | 10 | `0x7B` | `0x07420C` | `09573013` | 19 | `44 64 85 A0 CF D0 E8 E9` |
| 8 | `$48B0` | `$48CB` | 27 | 81 | 9 | `0x8B` | `0x074266` | `a7f73a25` | 9 | `42 50 A0` |

"effects using it" counts the 183 listed effects whose streams select that `$DC` slot (both voices, jumps
followed); "sustained users" are the subset whose stream carries an infinite `$E2` loop. Nine is the resident
set; DIR slot 16 is the driver's PWM pulse (`$1DC2`, docs/94 §6) and slots 32+ are per-song samples, not
resident.

Content sharing with FF6's resident set (`ff6_sample_library_generated.h` rows 0-7): **five rows are
byte-identical** — CT 0 = FF6 0 (`dca1f2f4`), CT 3 = FF6 3 (`b498c058`), CT 4 = FF6 4 (`a64e6372`), CT 5 = FF6 5
(`598d6641`), CT 8 = FF6 7 (`a7f73a25`). The test re-proves this from the two cartridges' bytes.

### 3.2 FF4 — the boot DIR at ROM `0x021858`, payload at ROM `0x02187C` (ARAM `$CA70`)

| slot | ARAM start | DIR loop | loop off | length | END hdr | END=1 LOOP=1 | ROM |
|---|---|---|---|---|---|---|---|
| 0 | `CA70` | `CA8B` | 27 | 63 | `0x97` | yes | `0x02187C` |
| 1 | `CAAF` | `CACA` | 27 | 63 | `0xD3` | yes | `0x0218BB` |
| 2 | `CAEE` | `CB09` | 27 | 63 | `0xA7` | yes | `0x0218FA` |
| 3 | `CB2D` | `CB51` | 36 | 54 | `0xD3` | yes | `0x021939` |
| 4 | `CB63` | `CB87` | 36 | 54 | `0xD3` | yes | `0x02196F` |
| 5 | `CB99` | `CBCF` | 54 | 72 | `0xBB` | yes | `0x0219A5` |
| 6 | `CBE1` | `CBE1` | 0 | **1044** | `0x01` | **no — one-shot** | `0x0219ED` |

The 7th DIR entry is a real 1,044-byte sample whose END block says END=1 LOOP=0, so the hardware plays it once.
It was **silently dropped** until this round because the builder's length walk stopped at 64 BRR blocks
(576 bytes); that is also the cause of docs/127 §8's "6 rows" statement (and of its "7th DIR entry has no
END-flagged BRR payload"). The walk bound is now 256 blocks (2,304 bytes), so the row is built and
`programMap[6]` maps it — which is what sustained FF4 effects `0x7C`/`0x7D` select (docs/127 §9's "program 6"
gap). **docs/127 is not edited; this paragraph is the correction.**

### 3.3 FF5 — the live DIR page `$1B00` (identical in 68/68 captures), payload at ROM `0x041E41`

| slot | ARAM start | DIR loop | loop off | length | END hdr | END=1 LOOP=1 | ROM |
|---|---|---|---|---|---|---|---|
| 0 | `4800` | `4800` | **0** | 36 | `0x8B` | yes | `0x041E41` |
| 1 | `4824` | `4824` | **0** | 36 | `0x8B` | yes | `0x041E65` |
| 2 | `4848` | `4848` | **0** | 36 | `0x8B` | yes | `0x041E89` |
| 3 | `486C` | `4887` | 27 | 63 | `0x7B` | yes | `0x041EAD` |
| 4 | `48AB` | `48C6` | 27 | 45 | `0xBB` | yes | `0x041EEC` |
| 5 | `48D8` | `48D8` | **0** | 18 | `0x97` | yes | `0x041F19` |
| 6 | `48EA` | `48EA` | **0** | 18 | `0x8B` | yes | `0x041F2B` |
| 7 | `48FC` | `48FC` | **0** | 18 | `0x8B` | yes | `0x041F3D` |

The resident blob is a u16-length-prefixed record (`u16 270` at ROM `0x041E3F`). **Correction to a claim in
the round's hand-off: FF5's resident set is NOT the same eight payloads as FF6's.** FF5 rows 0-6 are
byte-identical to FF6 rows 0-6, but FF5 row 7 (`f608ccaf89ce`, 18 bytes, loop-at-start) is a different sample
from FF6 row 7 (`a7f73a25`, 81 bytes, loop at +27). FF5's row 7 loops at its start; FF6's does not.

### 3.4 FF6 — the DIR words stored verbatim at ROM `0x052018`, resident blob at ROM `0x051EC7`

| slot | ARAM start | DIR loop | loop off | length | END hdr | END=1 LOOP=1 | ROM |
|---|---|---|---|---|---|---|---|
| 0 | `4800` | `4800` | **0** | 36 | `0x8B` | yes | `0x051EC9` |
| 1 | `4824` | `4824` | **0** | 36 | `0x8B` | yes | `0x051EED` |
| 2 | `4848` | `4848` | **0** | 36 | `0x8B` | yes | `0x051F11` |
| 3 | `486C` | `4887` | 27 | 63 | `0x7B` | yes | `0x051F35` |
| 4 | `48AB` | `48C6` | 27 | 45 | `0xBB` | yes | `0x051F74` |
| 5 | `48D8` | `48D8` | **0** | 18 | `0x97` | yes | `0x051FA1` |
| 6 | `48EA` | `48EA` | **0** | 18 | `0x8B` | yes | `0x051FB3` |
| 7 | `48FC` | `4917` | 27 | 81 | `0x8B` | yes | `0x051FC5` |

(The resident blob is a `u16 333` record at `0x051EC7`, and the DIR pairs are stored at `0x052018`.)

## 4. Every loop decision that changed

"Base row" = one cartridge sample (the bank also appends octave copies, counted separately). The change is in
the encoded row: a row that was a one-shot now carries a Loop-Start flag at its loop point and End|Repeat on
its final PSX-ADPCM block (`encodeSpuAdpcm`'s flags), the same two flags the Player acts on.

| game | rows before | looped before | one-shot before | rows after | looped after | one-shot after | rows whose decision changed |
|---|---|---|---|---|---|---|---|
| FF4 | 6 (slot 6 dropped by the 576-byte walk cap) | 6 | 0 | **7** | 6 | 1 (slot 6, END LOOP=0) | slot 6 added as the one-shot it is |
| FF5 | 8 | 2 (3,4) | 6 (0,1,2,5,6,7) | 8 | **8** | **0** | 0,1,2,5,6,7 one-shot → **looped** (whole-sample loops) |
| FF6 | 8 | 3 (3,4,7) | 5 (0,1,2,5,6) | 8 | **8** | **0** | 0,1,2,5,6 one-shot → **looped** (whole-sample loops) |
| CT | 0 (see below) | — | — | **9** | **9** | 0 | all 9 built; slots 0 and 5 whole-sample loops |

No already-looping row's loop *point* changed; the change is the looped flag (and, for the newly looped
whole-sample loops, the encoded loop start is block 0).

Per-row record (the END header is the cartridge's own byte at the walked END block; "sustained that select
it" is the measured infinite-`$E2` effect list from the census — a dash means the row changed but the change
is inaudible in that game because no sustained effect uses it):

| game | DIR slot / row | before | after | END hdr | sustained effects that select it |
|---|---|---|---|---|---|
| FF5 | 0 | one-shot | **looped at 0** | `0x8B` | — |
| FF5 | 1 | one-shot | **looped at 0** | `0x8B` | — |
| FF5 | 2 | one-shot | **looped at 0** | `0x8B` | — |
| FF5 | 5 | one-shot | **looped at 0** | `0x97` | `3C 69 80 84` |
| FF5 | 6 | one-shot | **looped at 0** | `0x8B` | — |
| FF5 | 7 | one-shot | **looped at 0** | `0x8B` | `87` |
| FF6 | 0 | one-shot | **looped at 0** | `0x8B` | — |
| FF6 | 1 | one-shot | **looped at 0** | `0x8B` | `DF` |
| FF6 | 2 | one-shot | **looped at 0** | `0x8B` | `21 FB` |
| FF6 | 5 | one-shot | **looped at 0** | `0x97` | `77 A7` |
| FF6 | 6 | one-shot | **looped at 0** | `0x8B` | — |
| CT | 0 | no row existed | **looped at 0** | `0x8B` | `50 5E 71 BE BF` |
| CT | 5 | no row existed | **looped at 0** | `0x97` | `6C 88 BB C0 C3 E0` |
| CT | 1,2,3,4,6,7,8 | no row existed | looped at 27 | `0x8B/0x9B/0x7B/0xBB/0x9B/0x7B/0x8B` | see the §3.1 table |
| FF4 | 6 | row dropped entirely (576-byte walk cap) | built as **one-shot** | `0x01` (LOOP=0) | `7C 7D` select program 6 |

**Why each changed row matters** (a row playing once where the cartridge sustains cuts the effect off):

* **FF6** — sustained effects `21 77 A5 A7 DF E1 FB` select slots 1 (`DF`), 2 (`21`,`FB`), 3 (`DF`), 5
  (`77`,`A7`) and 7 (`A5`). The changed rows used by a sustained effect are **1, 2 and 5**; rows 0 and 6 have
  no sustained user.
* **FF5** — sustained effects `06 0B 3C 69 80 84 87 8B AE` select slots 3 (`06`,`8B`), 4
  (`06`,`0B`,`3C`,`69`,`80`,`84`,`87`,`AE`), 5 (`3C`,`69`,`80`,`84`) and 7 (`87`). The changed rows used by a
  sustained effect are **5 and 7**. Slots 0-2 have **no** sustained user in FF5's effect bank.
* **CT** — of the 53 sustained effects, slot 0 is selected by `50 5E 71 BE BF` and slot 5 by
  `6C 88 BB C0 C3 E0` — the two whole-sample loops. Before this round CT had no resident SFX bank at all:
  the `"ff6"` branch built rows from FF6's library ROM addresses *inside the CT image* (unrelated data; most
  rows below the 32-frame floor), so an effect opened on the CT cartridge got wrong samples. CT now builds its
  own nine rows.
* **FF4** — 18 sustained effects select resident programs 0,2,3,4,5,6 (plus 67/68, which are not resident).
  Slot 6's row is the one the old length cap dropped; it is a one-shot by its END block but it is the program
  the sustained effects `0x7C`/`0x7D` ask for.
* **FF5 slots 0-2** — the pulse-train rows (see §5): the decision changed to loop, and that change is
  **inaudible in FF5**, because no sustained FF5 effect selects them. The hardware truth was applied uniformly
  instead of special-casing a game whose rows are the same bytes another game uses as a sustained source.

## 5. The pulse-train one-shot policy — kept where it belongs, not applied to the effects bank

The FF5 and FF6 sample *libraries* deliberately mark their tiny resident wavetables one-shot
(`tools/make_ff5_sample_library.py`'s `ONESHOT_SFX = {sfx1,sfx2,sfx3}`; the FF6 library's five tiny rows).
The evidence for that instrument-level policy, recorded in those generators, is real: their decoded bodies are
pulse trains (a DC run, full-scale excursions and a ramp), so wrapping one every ~1.5 ms emits a ~670 Hz buzz
instead of a note, and the user's own `instruments/ff5.instruments.json` records `hasLoop: false` for
sfx1/sfx2/sfx3. **That policy is untouched**; the test pins it (`kFf5LibrarySamples[0..2].hasLoop == 0`,
`kFf6LibrarySamples[0,1,2,5,6].hasLoop == 0`) so a later regeneration cannot silently revert it.

The **effects bank** is a different consumer: it reproduces the cartridge's effects, not an instrument
palette. The cartridge's END blocks say END=1 LOOP=1 for these bytes, the S-DSP would loop them, and the
effects that select them are measured to sustain. The same content is shared across games:

* CT slot 0 = FF6 row 0 = `dca1f2f4`; selected by sustained CT effects `50 5E 71 BE BF`.
* CT slot 5 = FF6 row 5 = `598d6641`; selected by sustained CT effects `6C 88 BB C0 C3 E0` and by FF6's
  `77`/`A7`.
* FF5 slot 1 = FF6 row 1 = `5b206275`, FF5 slot 2 = FF6 row 2 = `45a2bc21`; FF6 sustained effects `DF` and
  `21`/`FB` select them.

So the bank follows the END block's LOOP bit for all four games and records the reason in the code; the
libraries keep their instrument decision. `instruments/ct.sample_library.json` (the user's file) is read-only
for this pipeline and was not edited; its two `hasLoop=false` rows for the equivalent content are the
instrument library's rule, not the hardware's.

## 6. Chrono Trigger's resident SFX bank

`buildSnesResidentSfxBankForImport` gained a CT branch inside the V4 case. Two id facts matter:

* the import registry's driver id for the V4 family is `"ff6"` (the CT cartridge probes as
  `Ff6Variant::ChronoTrigger` through `probeFf6Rom`);
* **the shell stamps its own provenance id `"ct"` for the V4-CT variant** and passes that to this builder. A
  builder that only knew `"ff4"/"ff5"/"ff6"` returned null for the shipped call, and the shell silently fell
  back to the CT **music** slot bank — the "samples are wrong for CT" symptom. Both ids are accepted; the
  probe's variant, not the id, chooses FF6's or CT's rows.

The branch reads `ct_sfx_samples_generated.h` and refuses (null + a named `detail`) rather than fabricating a
bank when the image is not the one the table describes: the resident block must start at ROM `0x0740B6`, the
rows must be contiguous and in slot order, each walked length and END-block LOOP bit must equal the table's,
and the row's DIR loop offset must be a whole BRR block. Detail lines (measured):

```
Chrono Trigger resident SFX bank: 24 resident sound-effect row(s) = 9 base row(s) (0 one-shot, 9 looped,
2 of them whole-sample loops at DIR loop == start) + 15 octave copy(ies); 18 program(s) mapped (highest
0..17); 1360 bytes of SPU-ADPCM; the loop decision is each base row's END-block LOOP bit, not a library flag
FF4 resident boot SFX bank: 20 row(s) = 7 base row(s) (1 one-shot, 6 looped, 0 whole-sample) + 13 copies; ...
FF5 resident SFX bank: 22 row(s) = 8 base row(s) (0 one-shot, 8 looped, 6 whole-sample) + 14 copies; ...
FF6 resident SFX bank: 22 row(s) = 8 base row(s) (0 one-shot, 8 looped, 5 whole-sample) + 14 copies; ...
```

The **octave copies** are the pre-existing pitch-range policy (`PlayerOptions::PitchRange::ExtendSamples`):
after each base row the builder appends a +1- and +2-octave decimated copy with `octaveCopyOf` = the base
row's articulation index and a raised unity key, so a note above 4x unity is played by a copy at a lower
register instead of being clamped. The copy program is `slot + 6*octave`; with more than six base slots a
later base row/copy can shadow the same program number (measured: CT 9 of 15 copies reachable by program,
6 shadowed; FF4 11/2; FF5 and FF6 10/4). That collision is pre-existing and harmless for playback, because the
Player resolves a copy through `octaveCopyOf`, not through a program change; the test measures both counts
instead of asserting all copies are program-reachable.

## 7. Hardware corroboration (the MCP teammate's Mesen traces)

Independently of this round's reasoning from cartridge data, `mcp-sfx-verifier` loaded oracle captures in
headless Mesen 2 and polled the S-DSP register file (memory type 23) and ARAM, one instance per capture.

**A CORRECTION TO THE FIRST READ OF THESE TRACES, and it matters for the method.** The pre-hardening summary
(`scratch/ctsfx/mcp/evidence/_summary.json`) classified a voice as looping when its **ENDX bit was never set**.
That discriminator is wrong and the verifier measured why: **ENDX sets on EVERY END-block pass, including a
looping sample** (`41.spc` reads ENDX `$FF` for its whole 4.5 s window while slots 3/4 audibly loop with ENVX
pinned 125). "ENDX never set" only means the driver re-keyed before the sample reached its END block — a
confound, not a one-shot. The decisive measurement is the **sustained envelope run and the measured loop
period**: a loop holds ENVX > 0 for seconds (2.1-6.0 s in these traces) and repeats with a stable short
period, while a one-shot hit's envelope decays after about one pass.

Measured (voice, slot, longest ENVX > 0 run, measured loop period; captures 41/50/5E/BE/BB/6C/88/4B/58/42/A0):

| capture | voice | slot | held | period | verdict |
|---|---|---|---|---|---|
| 50 | 6 | **0** | 2.13 s | 1.3234 ms | slot 0 repeats |
| 5E | 6 | **0** | 6.02 s | 15.3408 ms (whole-sample profile) | slot 0 repeats |
| 41 | 6 / 7 | 4 / 3 | 4.50 s | 5.3403 / 1.2824 ms | loops |
| 5E | 7 | 3 | 6.02 s | 3.8298 ms | loops |
| BE | 6 / 7 | 2 / 4 | 0.25 / 6.02 s | 0.9570 / 0.1403 ms | loops |
| BB | 7 | **5** | 6.00 s | 0.0627 ms | slot 5 repeats |
| 6C | 6 / 7 | 2 / **5** | 6.0 / 6.01 s | 0.2688 ms (slot 5) | slot 5 repeats |
| 88 | 6 + 7 | **5** | 6.01 s each | 0.3781 / 0.3802 ms | slot 5 repeats |
| 4B | 6 / 7 | 2 / **6** | 6.0 / 6.01 s | 0.4060 ms (slot 6) | slot 6 repeats |
| 42 | 6 / 7 | 1 / **8** | 6.0 s | 28.96 / 13.3131 ms | slots 1 and 8 repeat |
| **44** | 6 / 7 | **7** | 4.51 s | 5.9659 / 5.9858 ms (pitch `0x0963`/`0x095B`) | slot 7 repeats: DIR `0x4856`/`0x4871`, 88-sample loop = 5.97 ms |
| 58 | 6 | 2 | 6.0 s | — | loops; its slot-6 episodes decay in 0.02-0.08 s with no KON, i.e. a HIT, not a loop |
| 83 | — | — | — | — | **excluded**: dp `$8E` read `0x84` then `0x85` during the watch, so the voices are not attributable |
| BB | 6 | 4 | 6.00 s | 195.0476 ms | **confounded**: ENDX rarely set, 20 key-on catches at pitch `0x0015`; the driver re-keys before the sample ENDs |

So the hardware traces show **all nine resident slots genuinely repeating while held** — including the two
whole-sample loops: slot 0 in `50` (Heavy sirens) and `5E` (Conveyor belt), slot 5 in `BB` (Machinery), `6C`
(Machine malfunction) and `88` (Object powering up), all of which the builder now loops from block 0; slot 7 in
`44` (Machine powering up), whose DIR loop `+27` the builder keeps. The MCP track, its tool
`tools/mesen_sfx_loop_probe.py` and the fuller report belong to `mcp-sfx-verifier`; docs/132 if the Lead asks
for it.

The hardware half of the claim therefore stands: the tiny loop-at-start rows are not one-shots on the S-DSP.

## 8. Verification

* `tools/devbuild.ps1 -Target akseq_core,ct_sfx_samples` — clean build, no warnings.
* `ctest --test-dir build-ui -R "^ct_sfx_samples$"` — **PASS, 807 checks** (`build-ui\tests\ct_sfx_samples.exe`).
  The test is fixture-gated on the four SNES ROMs and exits 3 (ctest SKIPPED) without them, like `snes_sfx`.
  It also proves the CT integrity gate can fail: an image whose row 3 END block loses its LOOP bit, and one
  whose row 1 walked length no longer matches the table, are both REFUSED with a named reason.
* The generator's own report (`python tools/make_ct_sfx_samples.py`): 183 captures / 183 listed effects /
  181 first-word streams / 2 second-word-only (`0x67`, `0x80`) / 170 two-voice / 73 fully-null entries /
  53 infinite-`$E2` effects / 51 `[LOOPS]` markers (the extra infinite ones are `E3`, `F4`); every stream
  walks to an End; the nine rows are the contiguous 513-byte ROM block.
* The header's provenance line passes `python tools/check_generated_provenance.py --check` once the Lead-owned
  mapping entry is present (it is: `ct_sfx_samples_generated.h` → `tools/make_ct_sfx_samples.py`).

The test pins: the nine CT rows (address, length, loop offset, END header, `brrEndLoop`, `hasLoop`) re-walked
from the CT ROM; the 5 CT↔FF6 shared rows byte-identical; the libraries' retained one-shot policies; the CT
bank's 9 base rows, `programMap[slot] = base row`, and 15 octave copies; that `"ct"` and `"ff6"` build the same
bank; FF4's 7 base rows (6 looped + slot 6 one-shot, 1,044 bytes); FF5's 8 looped with the **falsifiable
check** that the old `loopOffset != 0` rule would have called six cartridge loops one-shots; FF6's 8 looped;
and that a tampered CT resident block is refused rather than played.

## 9. What is NOT claimed

* **No sample bytes were edited.** The rows are the cartridges' own BRR, transcoded through the same
  `decodeBrr → transcodeSnesBrrSample → encodeSpuAdpcm` pipeline every other SNES bank uses. Only the loop
  decision and point come from the measured DIR/END data.
* **No audio-render comparison for FF4/FF5/FF6** is claimed here. The decision is hardware data (DIR + END
  bits) plus the measured effect-to-slot census; the CT oracle captures have the independent Mesen trace of
  §7, but no equivalent render-vs-hardware comparison was made for the FF4/FF5/FF6 resident banks this round.
* **FF5 slots 0-2's change is inaudible in FF5** (no sustained user). It is made for one uniform rule, not
  because a user-visible FF5 sound changes; the audible FF5 changes are rows 5 and 7.
* **The CT resident bank cannot serve every program an effect selects.** Effects also select program 16 (the
  driver's PWM pulse) and 32/33/34/38 (per-song samples the music loader loads). The bank maps resident slots
  0-8 only; sustained CT effects `E0..E3`, `B4`, `F4` use those programs and are a stated limitation, not
  fabricated rows. The same class of limitation exists for FF5 programs 5-7 in the music library path and for
  FF4 programs 67/68 (docs/127 §§7-9); this round narrows FF4's program-6 gap but does not close 67/68.
* **The octave-copy program-map shadowing** described in §6 is measured and reported, not fixed: the Player
  reaches copies through `octaveCopyOf`, so no sound is lost, but a program-number lookup of a shadowed copy
  would resolve to a different row.
* **`docs/127` is not edited.** Its FF4 "6 rows", its FF5 "same eight sample payloads as FF6", and its FF6
  library-`hasLoop` bank rule are corrected in §3.2/§3.3 and §4 above; the correction belongs in this record.

## 10. Files

* `tools/make_ct_sfx_samples.py` — new; the oracle generator (§2), hard-fails on census drift.
* `core/include/akseq/codec/snes/ct_sfx_samples_generated.h` — new, generated; nine CT rows + census constants
  + the loop-decision prose.
* `core/src/play/snes_auto_bank.cpp` — `buildSnesResidentSfxBankForImport`: CT branch and `"ct"` id alias, the
  hardware loop decision (`decoded.looped`, loop offset 0 kept), the 256-block length cap, and the detail line.
* `tests/ct_sfx_samples.cpp` — new; 807 checks (§8).
* `docs/131-sfx-sample-loops.md` — this document.
* Fixtures used but not committed: `CTSNES/`, `FF4SNES/`, `FF5SNES/`, `FF6SNES/` ROMs and snapshots, and the
  oracle pack at `I:\Music Work\SPC\CTSoundFX`. Evidence scratch (untracked): `scratch/ctsfx/loops/` (this
  round's probes), `scratch/ctsfx/mcp/evidence/_summary.json` (the Mesen trace summary).
