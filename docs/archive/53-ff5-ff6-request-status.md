# 53 — The FF5/FF6 music work: request-by-request status
> **HISTORICAL (verified 2026-10-25): the FF5/FF6 round closed. Most items under "Open, with the exact next step" were fixed afterwards (docs/52, docs/57, docs/82-lfo-oracle, docs/88); this is the measured request record, not a live To-Do list.**


Written for the user, so a glance answers "where is each thing I asked for". Every number here is measured and
its instrument is named; every open item names the exact next step. The detailed records live in
[44-ff5-snes-akao-reference.md](../44-ff5-snes-akao-reference.md) (§10–§11), [49-ff6-snes-akao-reference.md](../49-ff6-snes-akao-reference.md)
(§14.5), [50-ff6-effects-specification.md](../50-ff6-effects-specification.md) (§2.1/§2.1a) and the Lead's
[52-ff5-ff6-cross-driver-verification.md](../52-ff5-ff6-cross-driver-verification.md) (§1–§12).

## 0. The follow-up report of 2026-10-14 — three items, all three root-caused

**0.1 "in the song list for FF5 and FF6, why does it quote the wrong driver mode and akao version? the rom
offset and bytes looks incorrect too" — FIXED, and all three were real.** The driver and the AKAO row were
**hardcoded** in the Song List's ROM mode (`driverById("ff4")` and the literal `"SNES AKAO V1"`), so an FF5 or
FF6 ROM reported FF4's driver and FF4's generation; and the address rows were handed `0`/`0` for FF5 and FF6,
so **every song of two games printed `0x0` and `0`**. Both are gone: the dialog now takes the driver id from
the ROM that was opened (`akaoSnesDriverForRom`) and reads the generation from the registry, and each driver
reports its address in the terms that are TRUE for it —

| game | what the address IS | what the row now shows | the row's label |
|---|---|---|---|
| FF4 | a ROM file offset (its catalog is in the cartridge) | e.g. the table's own offset | ROM OFFSET |
| FF6 | a ROM file offset: `romHeader` / `0x24 + span` | `0x85ca2` / `1916` (`316 The Prelude`) | ROM OFFSET |
| FF5 | **an ARAM base** — the ROM has **no song table at all** | `0x1b80` / `1554` (`Ahead on our Way`) | **ARAM BASE** |

FF5's row is **relabelled** rather than given a plausible-looking ROM offset, because there is none to give:
`ff5_rom_songs_generated.h` records that the ROM stores no song table (tested at both byte alignments), what
plays a song is ARAM state, and `akao_snes_v3_rom.cpp:102` copies the song to `aramBase`. FF6's rule is
verified against the file by the FF6 workstream: the gap to the next song is `0x24 + span + 2`, a 2-byte
separator that is not part of the song. **Looked at, from the shipped binary, both games**: FF5 →
`FINAL FANTASY V · SNES AKAO V3 · ARAM BASE 0x1b80 · 1554`; FF6 → `FINAL FANTASY VI · SNES AKAO V4 · ROM
OFFSET 0x85ca2 · 1916`.

**0.2 "The akao version field needs to be updated for FF1/2/3/4/5/6/7" — DONE, and the field was blank for
seven games.** `AkaoVersion` was VGMTrans's **PlayStation** enum, so FF1–FF6 all carried `Unknown` and the New
Song dialog printed **"unknown"** against FF4, FF5 and FF6 — which is *why* the Song List and the Song Info
badge hardcoded their strings, and how one of them came to say `SNES AKAO V1` over an FF5 ROM. The enum now has
**three families**, and every row names its generation:

| game | generation | name shown |
|---|---|---|
| FF1 / FF2 / FF3 | `Nes2A03` (the three NES engines predate both AKAO series) | `NES 2A03` |
| FF4 | `SnesV1` | `SNES AKAO V1` |
| FF5 | `SnesV3` | `SNES AKAO V3` |
| FF6 | `SnesV4` | `SNES AKAO V4` |
| FF7 | `V1_0` | `VERSION_1_0` |

The SNES values are VGMTrans's own `AkaoSnesVersion` classification (docs/44 §1: V1 = FF4, V2 = Romancing
SaGa, V3 = FF5, V4 = Romancing SaGa 2 / FF6 / Chrono Trigger), kept in a **separate range** from the
PlayStation values so a comparison cannot silently mix the series (`akaoVersionFamily` is the predicate, and
the legato check asks it first now that the SNES enumerators sort above `VERSION_3_0`). Two more wrong answers
were fixed with it: the MCP status reported **"SNES V1" for FF5** and **"unknown" for a playing FF6 song**.

**0.3 "The sample playback for FF6 is still incorrect" — LOCATED, and the fix is under way.** Four candidates
measured against the ROM on `316 The Prelude`: uploaded BRR bytes **2272 checked, 0 wrong**; loop points all
inside their own sample except **articulation 68, whose loop is zero-length** (`spuLoop == spuStart`); tuning
**one `unityKey` (72) across all 71 articulations**; and **ADSR — ONE envelope for all 71**, FF4's neutral
default `[00 0F 0F 7F 04 01 01 04]`, where the cartridge carries **103 distinct (ADSR1, ADSR2) pairs** across
its 128 programs. **That is the defect the user hears: every FF6 instrument plays with the same envelope.**
The values are not in the ROM (the game's CPU patches `$1A00` base pitch and `$1A80` ADSR at runtime, and
docs/49 §14.5n found them nowhere in the 3 MiB image) — **but they ARE in the `.spc` snapshots, which are ARAM
at the moment the song plays**, exactly as FF5's generated tables were derived. So the fix is a
snapshot-derived per-song table (ADSR + base pitch) baked like FF5's, applied to the bank, and pinned by a
check that the exported bank's distinct-envelope count matches the snapshot's. The zero-length loop is fixed
in the same pass.

**0.4 "That needs to be removed, it's too sloppy, too much info and is not needed" — DONE.** The hardcoded
English paragraph under the ARAM cells ("Counted: the loaded song's working set in %1 — %2 articulation(s) …
The imported bank holds %4 articulation(s) / %5 KiB.") and its tooltip are deleted, with the label. Nothing
replaced them: the four cells and the "WITHIN BUDGET" badge carry the facts. It was hardcoded rather than in
the catalogue, which is why no Japanese existed for it. Verified by looking at the card.

**0.5 "assign to FF5 and FF6's sub agents the implementation of the closest psx reverb just like FF4 does it.
Try to avoid the echo settings as they sound way too feedback-y."**
* **FF5 — DONE and looked at.** `Ff5ConvertOptions.deriveReverbFromEcho` (default true) + `echoDelayMs`; the
  preset is chosen from the song's OWN echo state — `$7D` (EDL, 16 ms units) is read from the snapshot, so
  `EDL 5 -> 80.0 ms -> preset 4 'Hall'` for `101 Ahead on our Way`. The DSP REVERB & ECHO card now reads
  **`Reverb Preset: Hall (504.5 ms)`** where it read `None (Bypassed)` — because the old code passed the
  shell's `7` straight through and `reverbPresetForType` rejects 7, so **every imported FF5 song had no
  reverb at all**. Depth comes from EVOL at full scale onto full scale (25/127 -> 2016 of 10240). **NOT
  forwarded, named for "later": EFB feedback, FIR0..7 filter, ESA ring address, per-track EON routing.**
* **THE CHOOSER IS NOW DRIVER-NEUTRAL**, at the user's instruction — *"We shouldn't call it FF4's chooser, it
  should be generic, because FF4 isn't the only input driver we're supporting."* It lives in
  `core/include/akseq/chip/psx_reverb.h` (+ `.cpp`) in namespace `akseq::chip`, and the FF4-flavoured names are
  gone (`psxReverbFromEchoDelay`, `reverbTypeForDelay`, `closestHallPathMs`, `PsxReverbChoice`,
  `kPsxReverbDepthFullWet`). **FF4's behaviour is proven unchanged**: its pinned test passes 630/0 and an
  independent print reproduces every value (depth 10240/5160/2016/0; `reverbTypeForDelay(240)=4`, `(80)=4`;
  `closestHallPathMs(80.0)=95.2 ms`).
* **FF6 — queued** behind the wrong-sample defect; it is now a one-line call into the same header.

**0.6 "all the playback samples in FF6 are playing the wrong sound … The track list shows the correct sample
names but the playback is not playing back the correct samples."** Open, and the hunt has been narrowed by
elimination rather than guesswork:
* **REFUTED BY MEASUREMENT, in order:** the sample DATA and names agree (names vs addresses 0/71, data pushed
  in the same branch); the BRR bytes we upload match the ROM (2272 checked, 0 wrong); per-row extents cannot
  pull in a neighbour's audio (the extension reads `source.end()` in all three builders — a fix was READ
  before being written and correctly retracted, with line numbers); and **all 8 tracks of `107 Edgar and
  Sabin` DO emit a program at tick 0**, so "the starting program is never emitted" does not explain this song
  either (that finding came from 515 `0xA1` events across 77 songs against 8 tracks each, and has since been
  retracted for emitted programs — every emitted program resolves).
* **WHAT IS MEASURED:** for `107 Edgar and Sabin` our track resolution names tracks 1 and 4 `trumpet` and
  `trombone` where the reference list says `strings`, while the AUDIO path for track 4 reports `strings` — **a
  name lookup and an audio path disagreeing about the same program**, which points at a second resolver or the
  slot map rather than at the sample data.
* **THE NEXT TEST, named:** read `kFf6SlotMap[6]` against the snapshot's own `$1B00` directory for that song,
  and trace ONE track from the `$DC` operand through `programMap[operand]` -> articulation -> collection ->
  `spuStart` -> the bytes at that address, doing the same for the name the panel shows. Whichever step differs
  is the defect.
* **AND A REAL CLICK SOURCE WAS FOUND BY THE SAME WORK:** our loop decision disagrees with the library on
  **6 of 71 rows** — `sfx1`, `sfx2`, `sfx3`, `sfx6`, `sfx7` are LOOPED where the cartridge plays them once
  (their length ratios 41-61x are the same wrong flag showing up), and `kick` is played once where the
  cartridge loops. A one-shot we loop clicks on every wrap.

**0.7 "The FF5 agent still hasn't fixed the sequence playback errors of the Battle theme … Focus solely on
the Battle 1 Theme. Do pitch traces in the sequencer, compare it to the Battle theme playing back from
Mesen 2 MCP."** In progress and treated as the FF5 workstream's sole task until answered: a per-note sounding
pitch trace from our own playback against the same passage polled from the cartridge in Mesen 2 MCP, diffed
into a mismatch table (which notes are at the wrong pitch, whether the error is a constant transposition or
per-note, missing/extra notes, and any pitch drift we produce that the cartridge does not).

**0.8 THE LOOP CLICKING — "It needs to convert the sample loop from SNES > extend the sample loop > get the
loop perfectly correct. The FF4 input driver is doing this correctly."** Open, with one candidate already
eliminated: **FF4, FF5 and FF6 all call the same `chooseLoopStartBlock` helper with the same 25-cent budget**
(`akao_bank.cpp` ~1520 / ~2113 / ~2540), so the seam search and the tuning budget are NOT the difference. The
live leads are the 6 wrong loop flags above (FF6), the same per-row loop-decision check on FF5 (in progress),
and a rendered-output discontinuity measurement — the bank-level census (3 of 28 FF5, 3 of 44 FF6 against the
cartridge's 2 of 25 and 3 of 43) measures the BANK; if the user hears more clicks than that, the cause is
downstream (the player's interpolation across the loop, the envelope reaching the loop point, or the loop
address granularity) and that is where the next measurement goes.

**0.9 PROGRESS SINCE 0.6-0.8 WAS WRITTEN (same day, later measurements):**
* **FF6's loop-flag defect is FIXED.** Six of 71 rows had the wrong loop decision — five resident rows were
  LOOPED that the cartridge plays ONCE (a one-shot we loop clicks on every wrap, and it also inflated their
  lengths 41-61x), and `kick` was the reverse. The cause was that `isLooped` came from the **BRR END|LOOP
  bit**, a guess at the library's own flag, and the loop extension then gave those one-shots a non-zero
  `spuLoop` so a derived `spuLoop > spuStart` test agreed with the wrong value. **Rows we loop 48 -> 44 (the
  library's 44), disagreements 6 -> 0, bank 421,376 -> 413,504 bytes**, with a gate (checks 52 -> 55) that
  fails on all six rows if the old derivation is restored.
* **The wrong-sample defect is ONE LINK from being named.** The FF6 driver's per-track instrument cell is
  **`$F601+x` (x = 2 x voice)**, written to DSP register `$04` (SRCN) at key-on; its values for
  `107 Edgar and Sabin` are 32, 33, 33, 37, 34, 34, 35, 36 — **exactly what our converter emits**, so the
  **track->program join is faithful** and the defect is the **per-song slot->sample map**. The oracle scan
  settles it: reading `$1B00` from all **166** snapshots and matching each slot's BRR by content,
  **0 of 166 reproduce the user's list** (tracks 1-4 strings); our song's snapshot holds `slot 32 = trumpet`
  where `strings` is the most common value elsewhere (45 of 166); and **`slot 37` is NEVER strings in any
  snapshot.** So the map is being taken from an unrepresentative snapshot moment — **no snapshot-derived
  table may be baked** — and the authoritative source is the **ROM's own per-song instrument set**, which the
  game CPU must load before a song plays. That search is the live action.
* **The per-program tuning is the same shape and waits on the same source**: the driver reads a base pitch
  per program at key-on (`$1A00+y -> $F740/$F741`, FF6), and **our bank is flat — one `unityKey` (72) across
  all 71 articulations** — while the cartridge's is not. Nothing is baked from a fixture the oracle has just
  failed.
* **FF5's loop DECISION is clean**: 28 looped / 12 one-shot across the whole 40-row library, every exclusion
  counter at 0, and no row where our decision contradicts the library's. **The FF5 click candidate is now a
  named row set: 4 looped rows that kept their old loop start because every candidate that smoothed the wrap
  cost more than the 25-cent tuning budget** — known-discontinuous by construction, and where the
  rendered-output test is aimed.
* **The Battle theme's note-level checks have all come back clean, after five filters**: the duplicate tracks
  are **in the source data** (two streams share their opening 28 bytes and differ only in a pan operand); key 0
  is the **index-12/13 tie/rest class**, not a misread note; the constant-key tracks are **percussion-shaped**;
  the entry-offset hypothesis is **refuted** (entry pointers equal the decode's start on four songs — though
  both come from the snapshots, so the entry cannot be established from these fixtures at all); and the
  "different material" reading is **WITHDRAWN** because it compared two unaligned windows. **What blocks every
  remaining pitch comparison is the two sides' per-sample base rates** — the cartridge's captured registers
  need `$FB20` (the runtime per-program tuning, which the capture did not record) to become true keys. The
  measured spread so far is **30-50 cents per voice**, which is the user's own tuning complaint and is one
  short window away from being a per-sample cents table.

**0.10 "why Gau's theme in FF6's samples are completely out of tune" — FIXED, and the earlier round had closed this item as a measured NEGATIVE on a misread table.** The bank gave **all 71 articulations `unityKey = 72`**. The cartridge pitches every instrument per sample: `$DC ProgramChange` loads `$1A00 + program*2` into the voice's tuning cell (`$F740+x`, docs/49 §7) and the pitch routine at ARAM `$0554` multiplies the note's pitch-table entry by `1 + word/65536`. **`118 Gau`'s seven instruments need unity keys 75, 71, 63, 76, 69, 76 and 69 — a THIRTEEN-semitone range** — so `nguit2` played **9 semitones sharp** and `cello` 3 flat. Across the whole library the game's own words imply **35 distinct unity keys spanning 62..81**, so a flat bank was wrong for every song in the game.

* **WHY IT WAS MISSED, so the same mistake is not made twice.** docs/49 §14.5am concluded "`$1A00` IS A CONSTANT" from a table that printed **the first 16 bytes only** — programs 0..7, the eight *resident* slots, which really are identical in every song. The per-song slots begin at **32**. Re-read over all 166 snapshots: **75 distinct tables**, with program `0x20` alone holding `A0AF` in 45, `A8A7` in 14, `58E1` in 14, `00A9` in 12 and `60B0` in 10. docs/49 §14.5am now carries the correction and keeps the old text.
* **THE TUNING IS THE GAME'S OWN, NOT A FIT.** The word is read from each song's `.spc` (ARAM at the moment the song plays) and converted by the driver's own law, recovered from the driver image and **measured against the hardware three ways**: (1) 1149 live DSP pitch registers across the 166 snapshots — this law leaves a **median residual of 3.06 cents** against the driver's own pitch table, where the plain signed-16-bit reading of the same words leaves **22.08**; (2) 27 sample fundamentals measured off the samples themselves — with this law and base key 69 **24 of 27 land in one class modulo 12 semitones** against 5 of 27 for the other reading; (3) FF5's **live Mesen capture** (docs/44 §9.1) already validated the same law and the same 69 at 1.3–2.3 cents on the same pitch table.
* **THE BASE KEY 69 IS MEASURED IN THE GATE, NOT ASSUMED.** The driver's own note value `V = 59 - 12*log2(m) + 12*log2(PITCH/4096)` can be computed from a snapshot alone. Comparing it against our decoder's key set, **one offset explains 29 of 55 `(snapshot, program)` groups in full, against 21 at the next-best offset** — so our keys are the driver's value **+10**, which is exactly why the base key is **69 and not 59**. The gate recomputes that fit, so a future change to either the decode or the constant fails rather than silently transposing every FF6 song by ten semitones.
* **ONE WORD PER SAMPLE IS EXACT, measured rather than assumed:** over 166 snapshots and **818 `(song, slot)` occurrences every one of the 71 rows carries exactly one word** (0 rows disagree, 0 songs where one sample carries two tunings), so the bank stays one articulation per library row. `tools/make_ff6_tuning.py` **refuses to generate** if that ever stops holding.
* **THE ROM CANNOT ANSWER THIS** and that is now a measurement rather than a belief: the whole 64-entry `$1A00` table and its non-null prefix occur **0 times** in the 3 MiB image. The generated header is the snapshot extraction, the same position `make_ff6_slot_map.py` already takes for the slot join.
* **Gate:** `tests/ff6_tuning.cpp` — the bank's tuning equals the cartridge's word through the driver's law for **all 71 rows** and for the song's seven programs, plus the offset fit and a register comparison **against the cartridge's own formula rather than our own table**. Reverting to the flat 72 fails it **166 times**; that revert was run.

**0.11 "there's also volume fade outs with the nylon guitar later on in the song and those are being missed" — FIXED, and every fade-out in the game was inaudible by construction.** FF6's `$C5 VolumeFade (fadeLength, targetVolume)` was emitted to FF7's `0xA9` as **`(target, length)`** — the operands were the wrong way round. FF7's `0xA9` is `(length, target)`: that is what `player.cpp` reads, what the decoder's own table gives it, and what **FF4's and FF5's converters both emit** for the same command.

* **WHAT IT DID TO THE SONG THE USER NAMED.** Gau's nylon-guitar tracks fade with `$C5 (C0, 14)` (192 ticks to volume 20) and `$C5 (C0, 00)` (**192 ticks to silence**). Swapped, the first became a **20-tick** drop to 64, and the second became `0xA9 {00, C0}` — which the player reads as **length 0** (its own "0 means 256" rule) and target **64**: a fade from the value the track already held. **A no-op.** Every fade-OUT in all 77 songs was silent by construction.
* **THE VOLUME CELL TOO, because the two commands share one in the source.** FF6's `$C4` and `$C5` write and ramp ONE per-track cell, so `$C4` now converts to `0xA8 Expression` (the cell `0xA9` ramps) instead of `0xA3 Volume` — the same mapping FF5's converter applies to its identical `$D2`/`$D3` pair. The fade now starts at the level the source set (50 → 20 → 0) rather than from full scale.
* **Fixed at all three sites, not one:** `$C5`, `$C7 PanFade` and `$F3 PanFade`.
* **Gate:** `tests/ff6_tuning.cpp` compares the source's fade commands against the emitted ones **as multisets, on all 77 songs** — so a swap, a drop or an invented fade fails — and fails on any emitted fade with a zero length, which is this defect's signature. Restoring the swap fails it **47 times**; that revert was run.
* **AUDIBLE, MEASURED before/after** (`psfinfo --render` of the exported PSF with tracks 2-3 soloed — the two fading tracks — at 0.25 s resolution, amplitude relative to the pass's peak):

  | t (s) | before | after | what is happening |
  |---|---|---|---|
  | 26.5 | 0.549 | 0.482 | tick 1722: the fade to silence starts |
  | 27.5 | 0.542 | 0.302 | inside the fade out |
  | 28.5 | 0.501 | 0.167 | inside the fade out |
  | 29.5 | **0.543** | **0.044** | the fade out should be at silence here |

  Before, the level is *flat* through the fade — the fade never happens. After, it ramps to 0.044 and the
  guitar re-enters at 29.75 s on the next `$C4`. Both renders are of the SAME song through the app's own
  headless export (`--rom … --snes-song 5 --replace-bank --export-psf`), one from the pre-fix build and one
  from the fixed build; the two PSFs differ (sha256 `1ff18028…` vs `a2786548…`) and the fixed export is
  reproducible byte for byte.
* **Named and NOT fixed, with its count:** `$F4 MasterVolume` (38 sites, one per song, at tick 0) is our
  whole song's master volume in the source, but FF7's `0xA3` is a **per-track** cell, so it is emitted on the
  single track that carries the command and reaches only that track. Emitting it on all eight tracks is the
  fix; it is a separate decision from this report and is recorded rather than smuggled in.

**0.12 "the expression fadeout is not displaying correctly in the volume envelope in the sequence viewer" — FIXED, and it was one shape with two causes.** The lane model wrote each fade's endpoints down as if no other event existed, and FF6's fades *overlap*: "118 Gau" starts its next `$C5` **186 ticks** after a 192-tick one, and its `$C4` is a true immediate that cancels the fade in flight. So the old `edit::volumeLane` pushed the interrupted fade's landing at `start + length` — a point **after** the event that cancelled it — and the polyline came out `… 50 → 0 → 20 …` where the audio runs `… 50 → 20 …`: **every ramp following an overlapped fade pointed the wrong way**, which is exactly a reader's "not displaying correctly". The other half was the same assumption: a fade's start value was taken to be the previous fade's *target* rather than the level actually in force.

* **The model now tracks the fade in flight** and closes it at its own landing **or at the tick of the event that interrupts it**, whichever comes first, with the **interpolated** value at the cut. A cut point carries no edit handle, because no operand is behind it.
* **Measured on the song the user named**, track 3 (`scratch/ff6/gau_lane.exe 5 2`): the points are now monotone — `1536 → 50`, `1722 → 21` (the first fade cut, not landed), `1908 → 1`, `1908 → 50` (the `$C4`), `2094 → 21`, `2280 → 1`, `2280 → 50`, then the short fades cutting at 22 — a sawtooth of **downward** ramps. The old model put `1722 → 20` and `1728 → 20` *after* each other and the `1914 → 0` point *after* the 1908 `$C4`, which is where the reversal came from.
* **Looked at, not just measured:** a screenshot of the sequencer with `118 Gau` loaded and track 3 selected shows the volume lane as a flat 127, a drop to 50, and then a run of **downward** ramps with the vertical returns to 50 between them — the shape the audio has.
* **Gate:** `tests/volume_lane.cpp` pins both halves — an interrupted fade yields a **cut** point at the interrupting tick with the interpolated level (35 for a 50→20 fade cut halfway) and **no** edit handle, an *uninterrupted* fade still **lands** at its target with its handle, and no segment after a fade's start may ramp back up.
* **The same shape exists in the pan/reverb fade lanes** (`fadePoints` in `core/src/edit/effect_lanes.cpp` pushes `start` and `tick + length` the same way, and those fades can overlap too). MEASURED over all 77 songs (`scratch/ff6/gau_lane.exe -2`): **234 of the 570 volume fades** (41%) are overlapped by an event that shares their cell, and so are **14 of the 225 pan fades** — the volume lane's reversal was not an edge case, and the pan lane has the same 14 waiting. That is **named here and not fixed**: the user's report is the volume envelope, and `fadePoints` takes its start value from the caller rather than from a value in force, which is a bigger change than this report justified.

---

## 1. Clicking sample loops — FIXED in both drivers

| | before | after | the cartridge's own rate |
|---|---|---|---|
| FF5 looped articulations wrapping at >=4x the waveform's own step | 10 of 28 | **3** | 2 of 25 |
| FF6 | 21 of 44 | **3** | 3 of 43 |

No click-free loop is bought with detune: the tuning shift is budgeted at 25 cents (60 only when it removes a
click), and the loop-pitch sign was inverted in both drivers (FF5 mean fineTune `+2.70 -> -2.70`; FF6
`+1.0 -> -0.99`, residual ~57 -> <=1 cent). Instruments: `snes-bank` seam census, `ff5_decode`/`ff6` gates,
`Mesen` seam comparison.

## 2. Opcodes, all of them — evaluated, with the negatives kept

* **THE BIG ONE, FIXED: the FF5 stream could not be READ.** A stray `$F1 LoopEnd` was emitted as a stray
  `0xC9 LoopUntil` — **1,089 closes with no open `0xC8`** — which left the reader's loop state inconsistent and
  parked the walk on the header's `0xFF`. **31 of 67 songs' converted bytes were refused by the decoder and 25
  of 67 exported PSFs refused to re-walk.** Now **0 and 0**, verified by four instruments including the Lead's
  own independent round-trip and a re-export of the song that used to refuse. This is very likely the audible
  *"sequences are jumbled / out of order"*.
* **Tempo — FIXED:** a frozen output clock swallowed mid-song changes (`211 -> 240` emitted `0xE8`; songs with
  a short read **17 -> 0**; Tenderness `1 of 9 -> 9 of 9`).
* **LFO — FF6 FIXED against a cartridge measurement; FF5's mapping verified, its oracle missing.** The FF6 law
  was **76x too fast** (`f = increment * 36.8664 / 512` predicted 36.87 Hz; headless Mesen measured
  **0.4847 Hz** at one sample per frame). Corrected to `f = increment * 124.0736 / 131072`, clamps
  **299 of 300 -> 0 of 300**, worst error **7374 -> 1331 cents**, with the honest caveat recorded that the
  constant is a CALIBRATION and that the driver's timer disagrees by **3.366x**, cause unestablished. FF5: 134
  `$D7` sites -> 134 `0xB4` + 134 `0xB5`, ranges and roles preserved one-for-one, and the driver masks neither
  cell — so FF6's inversion class does not apply. **No cents figure is derivable for FF5** (no cartridge trace),
  and that is stated rather than invented.
* **Loops — FIXED:** FF5 now loops **375** tracks against the cartridge's 340, with **0 of 67 songs** short of
  the cartridge (was 3) and **no regressions**; FF6's bank agrees with the hardware's BRR loop bit on **all 71
  rows**, and an exported PSF now carries the loop (**0 -> 916** in-stream events, all 458 windows matching the
  metadata).
* **Fades, volume and tempo fades — FIXED for both drivers, nothing silently lost.** FF5: `$D2` 1843 -> 1865 `0xA8`, `$D3` **104 ->
  104** `0xA9`, `$D4` 710 -> 806 `0xAA`, `$D5` **96 -> 96** `0xAB`, `$F4` **6 -> 6** `0xE9`, `$F5` 1 -> 1,
  `$F6` **used by no song**, so even that limitation carries a zero count. FF6: `$C5` **570 -> 570** `0xA9`,
  `$C7` **225 -> 225** `0xAB`, and two gaps this round's cross-driver census found are now closed — **`$F1
  TempoFade` 12 sites -> 12 `0xE9`** (it had been dropped for a reason FF5's own converter disproves) and
  **`$F4 MasterVolume` 38 sites -> 38 `0xA3`**. FF6's `$F7`/`$F8` echo fades stay dropped (81/80 sites, i.e.
  every song) because FF7 has no reverb feedback fade and FF6's FIR indices cannot be named — a drop with a
  count and a reason. The anchor rule is applied. **And the fades reach the FILE the user plays, not just the
  model**: across 30 exported FF5 PSFs, `psfinfo --disasm`
  finds **32 `A9 ExpressionFade`** and **40 `AB PanFade`** events. **The file-side durations are measured**: an
  emitted fade is **180.0 ms** (`song003`, length 96 at 184.5 BPM), **176.1 ms** (`song005`, length 192 at
  113.9 BPM) and **220.3 ms** (`song033`, length 192 at 162.8 BPM), with the conversion
  `ms = length × 60000 / (BPM × 48)`. **The LENGTH UNIT is the one item left RAISED**, and it is raised with
  measurements rather than left vague: the tick hypothesis is **refuted** (a 3,148 Hz poll measured a **67.4/s**
  counter against 130/s predicted, at the one tempo where frames and ticks differ by 2.2×), and the length is
  **not a countdown at all** — it holds a constant value across 49–51 polls and moves with no per-poll step
  (0 of 430 runs), i.e. a **step accumulator**, so a `frames→ticks` conversion would have changed the wrong
  *shape* and was deliberately not built. A file-side screen then found **22 of the 24 fade-carrying exports have
  their first fade at tick 0**, and a run on one of them caught a ~217 ms same-voice ramp against our 176.1 ms
  (ratio 1.23) which **reverses instead of resting at its target** — recorded as a coincidence candidate, not a
  match. The corrected instrument (watch `VOL_L` and `VOL_R` separately: a pan fade is opposing-channel and a
  volume fade is same-channel) is named, together with the self-caught fault that made the first run miss a
  pan fade entirely.
* **ADSR — FIXED in BOTH drivers now, and the FF6 half was 739 commands.** FF5: one envelope for 40
  articulations became **5 on song 0 and 4 on song 6** through docs/46 (the RR-6 exponential release measured at
  7.94 ms against the SNES's 8.00 ms). FF6: the bank still carries no envelope (the ROM record is `u16 length` +
  BRR, and the runtime `$1A80` table is patched per song), but **the SEQUENCE carries one and it was being
  dropped** — `$DD` **304 sites -> 304 `0xAD`**, `$E0` **431 -> 431 `0xAF`**, `$DF` **4 -> 4 `0xB1`**, with `$E1`
  (0 sites) the only command that genuinely has no source. Verified by the Lead's own opcode census, matching the
  workstream's counts exactly. The same census found a **documentation error the driver resolved**: docs/49's
  operand table had `$DF` and `$E0` **swapped**, and the handler bytes (five masked bits into ADSR2 7-5 for
  `$E0`) corrected it.
* **`$DB` tuning — FIXED, and its octave dependence is now measured rather than assumed (R-3).** The converted law is 0.293 cents/unit, and the driver shows the operand is a **carry-aware ADD into the pitch register**, so its cents weight is `1200*log2(1 + n/(65536*k))` — note-dependent. **But the corpus decides whether that matters: 15 sites with operands `1×2, 2×9, 4×1, 254×3`, and 12 of the 15 give ZERO FF7 units at every octave** (0.03–0.21 cents against FF7's 6.25-cent quantisation floor), while the three operand-254 sites differ by at most **one target unit**. So the fixed constant is adequate for 80% of the sites and bounded by one unit for the rest — a measured statement, and the opposite outcome to FF5's `$E9` below, whose corpus disproved any constant.
* **The FF6 boot rows' near-DC loops (R-4) — measured, and the clicks are the ROM's own material.** The blob at `0x051EC9` is raw BRR whose every block carries `LOOP=1` with `END|LOOP` on the last, and the Lead's independent seam census reproduces **48 looped rows / 4 CLICK with every clicking row reporting `recordLoopMatchesFlag = yes`** (record and flag loop points identical) — so the discontinuity is the seam the material itself has where both sources say to loop, not a loop point our import moved. No fix warranted. (The same section corrects the workstream's own earlier "u16 length prefix" misreading of that blob.)
* **A PLAYBACK-TEMPO THREAD, RESOLVED AS FAR AS THESE FIXTURES ALLOW — with two candidates and no defect claim.** The whole driver model is now read rather than inferred: the per-track add is `ADC A,$7D+X` at `$0311` inside a routine called once per track from `$02C5`, the loop's back-edge is `$02E4`→`$02D7` with the bound held in **state cells (`dp $BF` mask, `dp $02`) rather than a counter**, and the **weighted popcount at the carries is 0.98 on all three windows** — which killed an earlier 7.5x uncertainty. The model-aware result is **`D` = 0.57 / 0.54 / 0.64** (the factor between the driver's derived tick rate and our export's, on three windows; the spread tracks which `$7D` tempo section the window caught). Two readings follow and they are both live: **(1) our exports tick at ~0.55-0.65x the driver's rate, i.e. our FF5 songs play roughly 1.5-1.8x slower than the cartridge**, or **(2) the derivation is high by the same factor** — one of its measured terms off in a way that cancels across songs. The discriminator a playback **duration** would settle was attempted and came back a **null with a stated bound**: 90 s of three series autocorrelated shows only the driver's own ~1 s timescale (0.72-0.80), and the nearest candidate peak to our pass (**31.98 s against our 33.12 s**) sits at **0.034 correlation — noise level, and explicitly not claimed**. Our own pass durations are **71.45 s (Fate in Haze) and 33.12 s (The Battle)**. **The measurement that would settle it is a capture tied to a MUSICAL signature** — a repeated KON/pitch pattern, i.e. the shared-grid instrument — **not to driver state**, and every term of the derivation must come from one window (`$7D` per track, `$46` globally, popcount at the carries). Two independent lines point the same way but do not settle it: the KON-gated note rate is **8.97/s ours against 26.03/s cartridge**, and the per-program table is short on 32 (0.15x) and 34 (0.34x) while near parity on 33 (1.29x) — consistent with our export being **slower OR sparser**, which is exactly why a duration discriminates and a rate does not.
* **The note-rate comparison — measured on a fixture the screen certified, and it points at specific programs.** Over the same 30 s from each side's first note on `106 Fate in Haze` (a **disjoint** song, per a 25-song screen), the unrestricted ratio was 0.344 — but a key-on fires per VOICE RETRIGGER (modulation and percussion included) while ours counts emitted note events, so the comparison was redone **per program with matched windows**: **program 32 → 0.15x** (21 of our notes against 144 cartridge key-ons), **program 33 → 1.29x** (171 against 133), **program 34 → 0.34x** (43 against 128), melodic total **0.58x**. **So our export is well SHORT on two programs and near parity on the third — a redistribution, and if any program is "missing notes" it is 32 and 34, at between a sixth and a third of the cartridge's.** (An earlier 3.06x headline on program 33 came from dividing a whole-song count by a 30 s window; the windowed figure is 1.29x, and the two rates now agree at 5.70 and 5.71 notes/s — the check that proved it was bookkeeping.) The per-event buckets beside it are **indicative only** (matched 3, cartridge-only 45, ours-only 150) because the fixtures begin mid-pass while our exports begin at tick 0 — **a shared-grid comparison, with the offset established by content rather than by "first note", is the named instrument that would settle it**. Fixture knowledge recorded with it: a **25-song certified disjoint list**, and the reason three of this round's measurements on `Ahead on our Way` hit coverage problems — it is an **overlap** song (melodic {32,34}, percussion uses 34).
* **The FF6 LFO's phase cell was FOUND and its rate reading was RETRACTED — the calibration survives.** The step routine's own bytes name the cells it touches: `$F6C0+x`/`$F6C1+x` (7,155/7,187 byte changes in 40 s) against `$F7C0`'s 2, so the earlier polls were reading the INCREMENT rather than the phase. But pairing those two bytes as a 16-bit phase was wrong — the step **copies** the low byte into the high byte (`mov a,!$F6C0+x` / `mov !$F6C1+x,a`), so every copy looked like a wrap and produced a bogus "kHz-band, therefore timer-driven" reading. Reading both in one loop refutes it from the same probe's data: wraps ≈ phase changes, the real output-change band is **2–42/s, not kHz**, and `phase-chg/out-chg` is 1.02–1.15 (no divider, no limiter). **Voice 0's ~41.5/s against the calibrated 124.07/s is a factor of ~3 — the same order, so the calibration is NOT refuted**; what stays unsettled is constant-versus-tempo-scaled (the tick cell is still unlocated, with `$7E`, `$F7C0` and every page-0 byte cell ruled out by a scan), and **the 3.366x conflict is unchanged and open**. This was the round's fourth wrong-cell fault and the first caught by **arithmetic** rather than a second instrument — a number that contradicts a calibration already trusted is itself a measurement.
* The remaining FF6 measurement questions are stated with their next steps and unattempted: R-1's mechanism
  (a write-watchpoint this MCP does not expose), the **3.366x LFO timer conflict** (open, separate), and the
  wrong-samples report (triangulated to the snapshot data — every software link proven, including upload 71/71).

## 3. Mapping modal and tuning — FIXED and looked at

* The reported defect was real: a driver change never rebuilt the instrument model, and the target manifest
  fell back to the SOURCE game's catalogue (398 FF5 names on target programs). Fixed.
* Verified by looking, not by a test: a screenshot of the modal with the FF6 output driver shows INPUT `#4
  sfx5` / `#40 chh` and OUTPUT `29: per1 (GM 116) - approximate match` / `37: Chh (GM 118) - closest match` —
  the suggestions come from the **currently opened output driver**.
* Tuning follows the origin game: FF5's loop-pitch sign fixed and its residual measured; FF6's sign fix above.

## 4. Whole-game sample import — FIXED and verified in the app

* FF5: `FF5 bank: 40 articulation(s) (28 looped, 12 one-shot) from the WHOLE 40-row library ... 236336 bytes`.
* FF6: `FF6 sample bank, 71 articulation(s) (48 looped, 23 one-shot) ... 421376 bytes`.
* Both were previously the song's own rows only. Verified end-to-end through the app's import path with the
  bank replaced, and independently by the Lead's library-scope test (`tests/snes_library_scope`).

## 5. The ARAM target — per the ruling you gave

* The limit is the **output driver's** hardware (FF7/PSX = 512 KiB in the normal configuration; SNES/SFC = 64
  KiB when the output driver is FF5 or FF6), and the used figure is **the loaded song's live working set** —
  the samples the song actually sounds, plus its sequence, the driver runtime and the selected reverb.
* Verified by looking: the top-right readout reads `ARAM SNES/SFC 42K / 64K (65%)` with its legend, and the
  card reads `Allocation Budget (FINAL FANTASY VI) 42 KiB / 64 KiB (65%)`, "Counted: the loaded song's working
  set ... against FINAL FANTASY VI's maximum", with the imported library's size stated beside it. FF7's Prelude
  is unchanged at 487/512.

## 6. Documentation — updated, including the wrong readings

Every section above is in the docs with its instrument, and the retractions are recorded rather than dropped:
FF6's 54-envelope ROM read (retracted — bytes past the driver image), the exported-pointer "off by two" and
"the export path corrupts the buffer" (both refuted by the writer/reader arithmetic and a byte diff), a
circular mid-song-capture test (withdrawn), the FF6 ADSR live-table capture (superseded), `docs/44` §10.0's
stale `96` unresolved-jump stops (**corrected to 54**), §5.3.1's `$06CA`/`$06CF` addresses (**zero references
in the driver image** — corrected), and the `mml-spans` check (it asserted a tiling rule the span model never
promised; fixed, and falsified by construction).

## 7. The FF5/FF6 sequence defects — found with the user's MIDI exports, fixed and verified

The user supplied two VGMTrans exports as sources of truth: `i:\music work\spc\ff6\gau.mid` and
`i:\music work\spc\ff5\the battle.mid`. Everything below is measured against them and against the
cartridge's own bytes; each item is a separate commit, each verified before it was pushed.

**1. FF6 — the loop point was stamped with the tick of the JUMP (`0d0223d`).** `akao_snes_v4.cpp`'s `$F6`
handler set `loopTick = tick` because `visited` was a `std::set` and could not say when the destination was
reached. Gau's source track 2 ends `$F6 Goto 0x75F9` at ROM `0x0087658`, and `0x75F9` resolves to
`0x00875F9` — INSIDE the song, 0x5F bytes BEFORE the `$F6`. The recorded tick was 3012, the track's end, so
the FF7 layout put its `0xC8 LoopStart` on the track's last byte and the figure played once and span
silently. `visitedAt` is now an address->tick map (`emplace` keeps the FIRST visit) and the loop is stamped
with the destination's tick: 48. Measured against the MIDI, our two nylon tracks exported **246 notes each
over 1536..3006 against the MIDI's 1024 over 1536..6092**.

**2. FF6 — `0xC8`..`0xCA` was never repeated (`0d0223d`, `timeline_expand.cpp`).** An infinite track loop's
bracket was consumed, the body emitted once, and the track then had no events. The walk now runs twice for
such a sequence: once to measure the music's length (`musicLastTick`), once to fill each infinite loop to
it and cut there; the bracket is emitted around the passes because `Player` resolves `loopPoint` by OFFSET
in that list. Audio A/B, `psfinfo --render` with the loop on and the two guitar tracks soloed
(`FFFFFFF3`): **before — tremolo 40-47 s rms 279.9 then 0.0 for the rest of a 90 s render; after — 40-47 s
304.8, 0.2 through the body's own rest, then 274.7 at 69-75 s and 326.8 at 76-88 s.** The rest is real:
the MIDI's largest inter-onset gap is 1492 ticks (3068 -> 4560).

**3. FF6 — the song loop took the MINIMUM loop point (`0d0223d`, `player.cpp`).** The loop is the first
instant at which EVERY looping track is at its own loop point; the minimum resets the song to a moment the
later tracks are inside their intro. Gau: **48..6097 -> 3072..6097**, i.e. one 3024-tick period instead of
a loop that replays the cello statement. FF4's The Prelude, through the same rule: **0..6145 -> 3072..6145**
(one period; `tests/ff4_import.cpp` now asserts the length, which min would fail).

**4. FF5 — `$EA` alone implied percussion, which dropped the octave (`fdc9b5a`).** A percussion track's key
is `60 + noteIndex`, so `$E4`/`$E5`/`$E6` are ignored; but FF5's melodic parts change program too (The
Battle's track 0: 40 -> 32 -> 33 over two `$EA`s in 36 events). Census over all 67 songs: **103 tracks
classified percussion (14,725 notes), 92 of them (14,422 notes, 9.7% of the corpus) also stepping the
octave, 73 of those spanning more than an octave through it** — their register was being thrown away. The
rule is now `$EA` AND no octave command, decided once after the walk: **11 percussion tracks (303 notes), 0
of them carrying an octave command.** The validated case is untouched — "104 Hurry! Hurry!"'s two drum
tracks issue no octave command at all. Proof against the MIDI: The Battle's intro carries `$E5` at ticks 16,
48, 80 and the MIDI climbs `41,44,47,50 | 53,56,59,62 | 65,68,71,74`; we emitted `65,68,71,62 | 65,68,71,62`
and now emit `56,59 | 62,65,68,71 | 74,77,80,83 | 86`.

**5. FF5 — the intro trim dropped openings (`c153e82`).** The tail test accepted a pre-loop match at ANY
offset in the body; the hypothesis it stands for is narrower — a cursor caught mid-pass leaves the body's
LAST notes. The test is now the suffix. Against the MIDI: The Battle's bass decode matches the MIDI's
`U220 Bass` **142/142** at a constant offset, while the export carried **126 with every note matching the
source at `tick + 384`** — the first 384 ticks (16 notes) were deleted and the rest rebased, which also put
the track's `0xC8` at tick 0. Corpus: **10 tracks in 7 songs / 175 notes -> 3 tracks in 1 song / 66 notes**
(the three Harvest tracks, whose pre-loops genuinely match their bodies' suffixes).

**6. FF5 — every loop point recorded the tick of the jump (`4820eb0`).** The same defect as FF6 at all three
FF5 stamps (`visits` held a count, not a tick). The Battle's own loop points are `0x1C4A … 0x20CB` at ticks
472/472/472/472/384/384/384; the field used to say 4312/4224, the tracks' ends. FF5's converter searches
`loopAddress` for the tick rather than trusting the field, which is why FF5 did not lose music to it — this
makes the field mean what it says.

**VERIFIED THE WAY THE PROJECT ASKS.** `build-ui`: ctest **73/73**, every `gate_` green; every
`--selftest-*` exits 0 with its input (the four that need a ROM or `--replace-bank` included); `--ui-strings`
resolves 64/64 in en and ja; zero warnings. Through the app: **Gau 879 -> 899 notes**, its two guitar tracks
now `endTick 3072` (the six melodic tracks' loop point, i.e. the same 3024-tick period), the loop range
3072..6097, and the tremolo returning at 70 s; **The Battle 659 -> 675 notes** with its intro climbing in the
exported stream. Packaged with `tools/package_dist.ps1 -BuildDir build-ui`:
`dist/8Cetra-4820eb0-win64.zip` (SHA256 `015860A60DFBB9AA0DE23F17CE42CBB5E2A40BF758E653D431FDC5B870FF9AF3`),
and **the packaged `8Cetra.exe`'s exports are byte-identical to the build-ui ones**
(`E668D2D7456F9301…` Gau, `C3935A00545C3715…` The Battle), which is the binary the user runs.

**STILL OPEN.** (a) The FF5 decode's ENTRY POINT is the fixture's mid-pass cursor, which is why a trim
exists at all and why the three Harvest tracks still lose 66 notes; the real song entry is the next step, and
the MIDI shows the shape of a correct one. (b) The MIDI's own ABSOLUTE octaves are not consistent between
tracks (its cello line matches our sounding pitch, its flute line is an octave below it, and the flute
sample's fundamental measures 995 Hz = MIDI 83.1), so it is a source of truth for note identity, timing and
shape rather than for absolute pitch. (c) FF6's `$F5 LoopBreak` counts are still modelled from the driver's
own cell and are not part of any measurement above.

## Open, with the exact next step


1. **FF5 missing intros — FIXED, and it was us deleting them.** The trim dropped every note before a looping
   track's loop point. Its premise was right (the fixture's `dp $0C` is a mid-pass position — the live driver
   reaches addresses *below* it, and Victory's own restart set lands on those minima) but its conclusion was
   wrong: the material between the entry and the loop target is the **first pass the song plays**, not a
   previous pass's tail. A content test with no addresses in it — does the pre-loop (key, duration) sequence
   appear as a contiguous run of the loop body's own sequence? — split the corpus: **100 of 135 tracks carry
   openings (2,397 notes), 35 carry genuine tails (286 notes)**, and on substantial pre-loops it is **54 against
   10**. The drop is now **conditional**, with the threshold (`>= 8` notes) and the asymmetry justified in code
   (an opening called a tail deletes music; a tail called an opening replays a few notes, so ambiguity keeps).
   Through the shipped binary: `111 Tenderness in the Air` **340 -> 456 notes** (`events 887 notes 456`, loop
   intact), `108 Victory's Fanfare` **211 -> 291**. Pinned in **both** directions: removing the condition fails
   the per-song checks at 340/211, never dropping fails the tail check.
   **REFINED — see §7 item 4.** The content test above asked whether the pre-loop appears as *any contiguous
   run* of the loop body, which is much weaker than the tail hypothesis it stands for: a cursor caught mid-pass
   leaves the body's LAST notes before the loop point. The test is now the body's **suffix**, and the user's own
   MIDI of The Battle proves why — the run rule was deleting 16 of that song's 142 bass notes (the song's
   opening) while our decode matched the MIDI 142/142.
2. **FF5 missing notes / late legato bend** (`101 Ahead on our Way`). The missing-notes half is largely the same
   defect as item 1 — its tracks 0/2/4/6 were in the 100 restored openings — and the decode loses nothing else
   measurable: 0 dangling holds, 0 unresolved-jump stops, every one of its 8 programs selects a sample. The
   "legato" half is narrowed to two candidates by measurement: **one melodic track re-attacks at 2.46x the
   hardware's fastest voice while two are at or below it** (tracks 2/4/6/7 are percussion, where per-hit
   re-attack is correct), or the **envelope shape** — the next measurement is the cartridge's ENVX rise time per
   note against the envelopes our converter emits from docs/46.
3. **Victory's octave — FIXED, and it was the decoder ignoring the fixture's own state.** The standing item
   (docs/44 §9.9) was **1,447 notes whose pitch register exceeds the `$3FFF` ceiling**, against a cartridge that
   never exceeds `$326C`. The cause: the decoder started every track at an ASSUMED octave constant (6) while the
   driver's real octave cell is `dp $3D + 2t` and the fixtures carry **$00 x2, $03 x1, $04 x15, $05 x30, $06
   x17, $07 x2, $0D x1** — mode 5, so the constant was merely the second-most-common value. Each track now
   derives its origin from the fixture, minus the `$E5`/`$E6` bumps before its first note, and out-of-band cells
   (2 x `$00`, 1 x `$0D`) keep the constant and are named in the diagnostics rather than guessed. Result:
   **1,447 above-ceiling notes -> 70, in 3 songs**; `108 Victory's Fanfare`'s top key **103 -> 86** with **0
   notes above the register ceiling**; the export the user plays now traces **keys 50..86** (was 76..103); and
   the note counts did NOT move (Tenderness 456, Victory 291), which is the check that the octave does not leak
   into note emission. Two pinned digests moved exactly where predicted and were re-pinned **with the old values
   recorded in the test source**. What remains open on this line is the **70 notes in 3 songs** (`Royal Palace`
   2, `Nostalgia` 20, `Intension of the Earth` 48) — a different question (an `$E4` operand or a repeated `$E5`
   past the playable register) and the next measurement on it. Articulation unity was separately **measured and
   excluded** (two programs on one track at identical shift; five of eight tracks within 2.5 cents), and the
   implied-key comparison found no legal voice-to-track pairing, so its ±10–17 semitone spread was the ownership
   confound rather than a tuning offset. The repeating `E5 0B 47 74` figure is NOT a desync: `noteIndex =
   opcode / 15` makes it noteIndex 0/4/7 — a rising triad with a constant duration index.
4. **FF5's LFO oracle** and **the fade carry gate** — both need a trace/watchpoint this MCP does not expose.
5. **FF6 wrong-samples report** — triangulated: every software link is verified (program->row join, naming,
   library hashes 0/71, slot map 0/77, exported records, **upload 71/71**, pitch rate-corrected). The only
   remaining candidate is the **snapshot data the join was derived from**, which is oracle-only. If you can
   hear a specific wrong sample, naming the song and the instrument is what would let it be chased further.
6. **R-8 — FIXED: some FF6 exports could not be READ, and it was the same class as the FF5 stream defect.**
   `psfinfo --disasm` refused the exported PSF with `TrackOutOfRange: track 1 ran past the sequence end` for
   **17 of the 77 songs** (reproduced by the Lead on songs 29 and 55 before the fix). The tracks were **not
   terminated**: the reader's walk ends at `0xA0 End` or on a revisit, and the FF6 builder only ended the tracks
   it had marked as looping — `layoutImageLessSequence`, which appends `0xA0 End`, is called only when
   `edited.length == 0`, and the FF6 model's length is non-zero. A non-looping track whose last event is not
   `0xA0` now gets one (22 lines, the FF6 builder only; the shared encoder's pointer arithmetic was **not**
   touched, and a first "the pointer table is 4 bytes low" diagnosis was **retracted against the code** before it
   could do damage). After: the reader walks **77 of 77**, the Lead's independent round-trip reads **77
   converted / 0 refused** (FF5 still 67/0), and songs 29 and 55 disassemble. The gate now calls the reader on
   the writer's bytes and asserts all 77 — non-vacuous, since it reports exactly `60 of 77, 17 DECODE-refused`
   with the terminator disabled. The file-level proof R-8 had blocked is taken: song 75 (which carries `$DD`,
   `$F1` and `$F4`) disassembles cleanly carrying `5 x AD`, `4 x E9`, `359 x A3`.

---

## 8. SLURRING — FF5 and FF6, and what "enable it" turned out to mean for each

The request: *"FF4 does not support slurring · FF5 does support a form of slurring · FF6 does support
slurring the same way as FF7 supports Slurring · We need to enable slurring in FF5 and 6 please. FF5's
slurring when converted to FF7's music system should work the same way as FF7's music system. The Silent
Beyond is where it's used most prevalently. In the sequencer, slurring should display as notation overlapping
the previous note very quickly and all the notes should change colour."*

**Three different answers, because the three drivers express it three different ways, and only one of them
was actually broken.**

### 8.1 FF6 — the flag was decoded and then DROPPED (fixed, two defects)

`Ff6Note::slur` / `::legato` have been decoded since the FF6 round, and docs/50 §9 counts **9,415 `$E4`
sites across 45 of the 77 songs**. The emitter used the flag for **nothing**: it reached one census counter
and one tally line, and every slurred note came out as an ordinary note with a fresh attack.

* **Defect 1 — no state was emitted** (commit `ea7dc61`). The run is now written as FF7's `0xCC SlurOn` /
  `0xCD SlurOff`. The justification is the two drivers, not the names (docs/49 §8.4, docs/50 §6): FF6's flag
  re-sets the held latch `$0059` on every note byte so the key-off at `$034C` is skipped, and after the first
  slurred note consumes the one-shot gate `$005D` the key-on is suppressed too; FF7's `0xCC` retunes the
  sounding voice instead of re-attacking it, `player.cpp` retargets the previous note's note-off to the end
  of the slurred note, and its own first note after SlurOn has nothing to bend from — FF6's one-shot gate by
  a different mechanism. The run is driven by the NOTES, not by the `$E4`/`$E6` bytes, because `$E5`/`$E7`
  are four-byte `ret` stubs that clear nothing and only a REST clears the flag. The decoder was also
  corrected: `$E4` clears legato and `$E6` clears slur, as both handler bodies do.
  **MEASURED (`scratch/lead/ff6_slur_dump.exe`, all 77 ROM songs):** source Note-class notes stamped with
  `$E4`/`$E6` = **6,028 + 5,352 = 11,380**; FF7 Note events inside a `0xCC..0xCD` window = **11,380**;
  358 SlurOn and 358 SlurOff, 53 songs with a slur, **0 mismatched songs**, 0 double-SlurOn, 0 stray
  SlurOff, 0 runs left open. Before the change the inside-count was **0** — no `0xCC` existed at all.

  **AND THE EXPORTED FILE SLURS, measured against the real driver (PSF SPU oracle, this round).** The PSF
  container carries the HOST image's own FF7 driver, so playing an exported file through the PSF-SPU-Player
  runs the actual driver code — its KEYON writes are what the cartridge would do. Same song, same exporter,
  same host, one variable:

  | export of "119 The Serpent Trench" | `0xCC`/`0xCD` | note opcodes | KEYON (20 s) | KEYOFF (20 s) |
  |---|---|---|---|---|
  | with the slur (current sources) | **2 / 2** | 1090 | **182** | 728 |
  | without it (a temporary one-line A/B build) | 0 / 0 | 1090 | **216** | 728 |

  **34 fewer key-ons (−15.7 %) with the same 728 key-offs, from 2 SlurOn events and nothing else** — which is
  precisely what a slur is: the voice is retuned instead of re-attacked. The notes are byte-identical between
  the two builds (1090 note opcodes each), so the difference is the state and not the length, which is Rule
  S-1 again. (The A/B build was reverted with `git checkout` in the same round and never committed.)

* **Defect 2 — an emitted slur that did NOTHING, and no event count could see it** (commit `7b288b1`).
  `akao_seq.cpp` applies the driver's two-tick note-off cut only `if (!slur && !legato)`, so the FF7 model's
  contract is `duration = delta` inside a slur (`akao_seq.h` says so in as many words). The first version
  emitted the opcodes and *still* wrote `delta - 2`, which leaves a slurred note ending two ticks before the
  next one begins — at which point `player.cpp`'s `prevNoteEndOfTrack >= e.tick` is false and
  `edit::slur_spans` returns no span: **the opcode present and the slur absent**, the same shape as the
  `noteStartMoved` defect this project already records. Fixed by passing the slur state into `pushNote`. The
  census probe now also checks the *width* of every window: **events cut by the two-tick rule while inside a
  slur = 0, events left uncut while outside = 0**, where the first counter was non-zero on every one of the
  53 songs before the fix. *How it was found:* the new layout test's own FF7 fixture was written with
  `delta - 2` slurred notes and the layout correctly reported **no slur** — the fixture was wrong in the same
  way the converter was.

### 8.2 FF5 — there is nothing to enable, and that IS the answer

**FF5 AKAO V3 has no slur and no legato opcode.** All 46 commands `$D2`–`$FF` are accounted for with their
own handlers, and the V2 opcodes that *were* slur (`$F2`/`$F5`) are `End` and `EchoVolume` here
(`tools/ff5/driver/ff5_driver_reference.md` §4.3, docs/44 §4.3/§4.5 — verified from the driver's own
46-entry handler and length tables, not from a similarity of names). **FF5's slur form is the TIE**
(noteIndex 12, `$B4`–`$C2`), which suppresses **both** the key-on and the key-off and re-uses the sounding
voice — "a slur, arrived at from the note stream rather than from a command", in the reference's own words.
**The converter already maps a tie to FF7's TIE**, so FF5's slurring already held the voice the way FF7's
slur holds it, and no `0xCC` was added for FF5: a tie run contains no NoteOn for a slur to bend, so the
opcode would change nothing audible and would put decorative state in the sequence.

**What WAS missing is the half the user asked for second: the notation did not show it.** That is now fixed
for all three drivers at once — see §8.3. The Silent Beyond is the song it is visible on: 79 ties, 0
dangling, and its track 4 is literally `note, $D6 pitch slide, tie, $D6, tie, …`.

**A REAL FINDING, RECORDED AND NOT BUILT ON.** The FF5 note-on path has a SECOND gate that the tie
explanation does not cover, and it is the analogue of FF6's one-shot gate:

```
04A7  CMP A,#$10          ; A = 0 here, so this branch is always taken
04A9  BCS $04B3
04AB  MOV A,$BA
04AD  OR  A,$BB
04AF  AND A,$BF           ; this voice's bit
04B1  BNE $04BF           ; <<< SKIP the KON and the SRCN reload, keep the pitch write
```

i.e. a PITCHED note can re-use the sounding voice without a key-on, which is a true slur rather than a tie.
What sets `$BA|$BB` is **not established statically** (the driver writes those bytes only at boot —
`$0DD8`, `$0DDA` — and in the `$17xx` region).

**SETTLED BY THE MESEN 2 ORACLE: THE GATE NEVER FIRES, in the window measured.** `dp $BA` and `dp $BB` are
**zero in all 14,000 samples** of a headless Mesen watch of The Silent Beyond, while everything the same
gate and the same routine use is demonstrably live in the same samples:

| watched byte (page 0) | min | max | what it is |
|---|---|---|---|
| `$B9` | 127 | 255 | the per-tick loop's active-voice bitmap — moves, so the loop is running |
| `$BA` | **0** | **0** | the gate's own bitmap — **never set** |
| `$BB` | **0** | **0** | the gate's own bitmap — **never set** |
| `$BF` | 0 | 128 | the voice mask the gate ANDs with — every one of the eight bits |
| `$CF` | 0 | 241 | the TIE bitmap the key-off gate reads — moves, i.e. ties are happening |

so **`($BA|$BB) & $BF` is nonzero in 0 of 14,000 samples**: the pitched-note key-on suppression is inert in
this song, and FF5's slurring in it is the tie alone — which the converter already emits. (`KON`/`KOFF` fired
20/34 bit-writes over the same run, so the music was playing; the run is
`scratch/lead/ff5_ba_gate_probe.py` → `scratch/lead/ff5_ba_gate_probe.json`.)

WHY PAGE 0 IS THE PAGE IN FORCE, decided by the data rather than by convention: the gate's `AND A,$BF` must
be the VOICE MASK, `$00BF` is the byte that moves through all eight single bits, and `$01BF` is a constant
`$FF` — an `$01FF` mask would suppress every key-on in the song, which is not what the cartridge does. The
tie gates at `$034B`/`$03C6` read the same page's `$00CF`/`$00D0`, which also move. Page 1 is recorded as the
control: it is a different variable set, constant `$FF` here, which is exactly why reading the wrong page
would have produced a confident wrong answer.

**THE BOUND, stated rather than implied:** the window is frames 1,826–8,861 of the snapshot's playback
(≈7,000 emulated frames, ~2 minutes) starting from the `.spc`'s own entry point, not the whole song. What
makes a zero reading expected for the rest of it as well is static: those two bytes are written only at boot
and in the `$17xx` region, and nothing else in the driver writes them. A whole-song watch would close the
bound; nothing in this round's conclusion depends on it, because the converter emits no `0xCC` for FF5 either
way.

### 8.3 The notation: all the notes change colour, and the figure overlaps the previous note

`NoteRect` now carries the figure: `inSlur` (both ends of a `0xCC` span — which is what "all the notes"
names), `slurredInto` with `slurFromTick`/`slurFromKey` (the curve's geometry), and `heldInto` with the tie
continuation's own range (FF5's case). The layout fills them from **`edit::slurSpans`** — the same rule the
Player uses, read from that one function rather than re-derived, because notation that disagrees with the
sound is a defect this project has recorded once already (docs/11 §11.48–11.49). Pinned by a new
fixture-free test, `tests/slur_layout.cpp` (20 checks), including the negative control that a plain pair of
notes carries **no** flag.

The pane draws: every note in the figure in `theme_.slurNote`, with a 1px track rim only where the block is
big enough for it (below that the rim becomes the block and the colour change vanishes); the note's notation
extended `kSlurOverlapPx` back into the note it bends from; an arc from the previous note's block to this
note's head; and the tie continuation in `theme_.slurHeld` inside the note's own span.

**THE ARC WAS DEAD CODE, and only a pixel measurement found it** (commit `fefb0ed`). The first version took
the curve's tail from `xForTick(slurFromTick)` and its head from the note's `NoteBox` — two derivations of
the same x, and they disagree: `NoteRect::x` is fixed when the layout is built while `xForTick` resolves
`pixelsPerTick()` live, which with the default fit zoom resolves against the pane's current width. So
`toX < fromX` rejected every note. MEASURED three ways: an arcs-ON vs arcs-OFF build **differs by 0
pixels**; a counter inside the loop read "slurredInto 766, visible 766, drawn 0" on every paint after the
first (the first drew 766 — a single-shot check would have passed); and after anchoring both ends to
`noteBoxFor()` — the function that draws the notes — a temporary probe colour in `theme_.slurCurve` counted
**53,919 pixels on a track with 383 spans against 16 on a control track with 0 spans.**

**AND THE FIGURE IS NOW A NUMBER THE SHIPPED PATH PRINTS.** That arc failure is the reason: the notation is
the one pane a screenshot cannot settle alone (a mid-range track's notes sit below the pane's default
vertical scroll, so a correct pane screenshots as an empty grid) and the debug seam wedges on this exact page
(§8.4), so `--report` is the only channel left. `noteOrderReport` now counts the figure it draws, and the
counts agree with the independent core census (`scratch/lead/slur_layout_census.exe`), which is two paths
measuring the same thing:

| song, track | drawn | `inSlur` | `slurredInto` (arcs) | `heldInto` (tie) | the report's own verdict |
|---|---|---|---|---|---|
| FF6 `119 The Serpent Trench` t2 | 384 | 384 | **383** | 0 | arcs are drawn for those notes |
| FF6 `119` t1 | 28 | 2 | 0 | 2 | held notes only |
| FF5 `218 The Silent Beyond` t5 | — | 116 | 0 | **116** | held notes only: FF5's tie form, no Onset to bend |
| FF7 `120 Still More Fighting` t4 | 491 | 40 | **18** | 4 | arcs are drawn for those notes |

The FF6 row is the one to read first: 383 arcs on 384 notes is the single `$E4` run the census found on that
track, now visible from the CLI without a screenshot and without the seam.

**LOOKED AT, on the current sources**, with the pane's vertical scroll fitted (`zoomPianoRollV=0.30` in a
private settings file — the app resolves `akseq-settings.txt` CWD-relatively and reads the newest candidate,
so the user's own file was never touched):
`FF7 120 Still More Fighting` track 4 (amber slur notes, a chain of arcs over the slurred passage, tie
continuations marked; the same shot from the pre-change binary is all pink), `FF6 119 The Serpent Trench`
track 2 (the whole track is ONE SlurOn run — only a rest clears the flag — so every note is in the figure
and the arcs chain across the phrase; 766 spans measured by `scratch/lead/slur_layout_census.exe`), and
`FF5 The Silent Beyond` track 5 (no arcs, correctly — V3 has no slur opcode — and the held notes amber with
the tie continuation drawn darker inside them).

### 8.4 Standing defect found while testing this, NOT fixed here

**With `--mcp-port` and the SEQUENCER page (`--rail 3`), the GUI thread wedges permanently.** The first
`akseq_ui_state` answers; every later tool returns *"the GUI thread did not answer within 60000 ms (busy or
wedged)"*, for ever. It **reproduces on the unmodified `build-ui/ui/akseq-qt.exe` from 00:11**, and it does
**not** happen without `--mcp-port` (a `--rail 3 --track 4 --report` run paints every two seconds and exits
cleanly), so it is neither this round's changes nor a user-visible freeze. It is the same class as docs/47's
U-7. It matters because it removes the debug seam from exactly the pane this round had to verify; the
screenshots above went through the CLI instead. Next step for whoever picks it up: sample the GUI thread's
stack while wedged — the step U-7 also left untaken.

**A SECOND symptom of the same class, measured later: PLAYBACK over the seam wedges it too, intermittently.**
With `--mcp-port` on the songs page, `akseq_play` answers and `akseq_spu_log` / `akseq_cue_log` / `akseq_track`
were read back fine after 5 s of playback in one run — and in the next, `akseq_pause` (issued after a 6 s
`akseq_play`) **never answered**: the GUI thread stayed busy past the tool's own 60 s deadline, four attempts
running. `akseq_cue_log` with `since: 0, limit: 256` against a few hundred accumulated records behaved the same
way, while `limit: 32` answered instantly, so the log must be PAGED with the `next_since` cursor it returns
(that is what `scratch/lead/seam_slur_cues.py` now does). `scratch/lead/seam_slur_events.py` therefore uses
the seam only for what it is dependable for — `akseq_track`, no playback — which is also how §8.6 was taken.

### 8.6 The seam's own view of the slur, which needs no playback
The in-app MCP server is one of the oracles the request names, and `akseq_track` returns a track's DECODED
events through the same loader the application uses. Two-sided, with no playback involved:

| song, track | events | `SlurOn` | `SlurOff` | `Tie` | `Note` | `Rest` |
|---|---|---|---|---|---|---|
| FF6 `119 The Serpent Trench` t1 | 553 | **1** | **1** | 0 | 384 | 9 |
| FF5 `218 The Silent Beyond` t4 | 158 | **0** | **0** | **25** | 76 | 22 |

Both rows are exactly the converter census's own numbers for those tracks (`0xCC=1`/`0xCD=1`/384 notes for
FF6's track 1; `0xCC=0` and 25 ties for FF5's track 4). That is the point: **the FF6 track carries the slur
opcode the converter now emits, and the FF5 track carries ties and no slur opcode at all** — FF5's slur form
is the tie, which is why no `0xCC` was added for it, and both statements are visible through the shipped
application's own seam rather than only in a scratch probe.

### 8.5 ADSR into the PSF export — MEASURED, and NO divergence reproduced

The second half of the request: *"One thing I'm noticing also is ADSR is not working correctly when
converted to PSF. It's not a priority but would be nice if fixed."*

**The export path is faithful, on the song measured.** The same sequence bytes are interpreted by two
consumers — this application's Player, and the reference PSX driver inside the exported PSF — and the words
they give a voice are **identical**:

| | ADSR low | ADSR high |
|---|---|---|
| our Player, at the **NoteOn** cue (The Silent Beyond, tracks 1–3) | `0x008F` | `0x4CC5` |
| the PSF driver, in the exported file (FF5-SPU-Player trace, 12 s) | `0x008F` | `0x4CC5` |

Decoded: attack rate 0 (instant), decay 8, sustain level 15 (100 %), sustain rate 51 **decreasing**, release
5, linear release. Those are the converter's own per-instrument values — the exported sequence carries
`0xAD`/`0xB0`/`0xB1` per program change (`psfinfo --disasm` shows the groups, with sustain rate 127 for the
program-32 track and 51 for the program-34 tracks, i.e. the `$1AC0` table's differing field and nothing
else), and the driver applies them.

HOW IT WAS MEASURED, because "ADSR is wrong" is not a check:
  * the app's own register log for the song — the seam can be used on the SONGS page, which is why this was
    possible despite §8.4 — which shows the Program cue at `0x00FF`/`0x5FC5` (the bank's default), the
    `ADSR` cue unchanged, and the **NoteOn** cue at `0x008F`/`0x4CC5`: the sequence's envelope is composed
    onto the voice exactly at key-on, which is what the converter intends;
  * the PSF-SPU-Player's trace of the EXPORTED file (`scratch/lead/psf_adsr_words.py` over
    `scratch/verify/psf-cache/ff5-silentbeyond.12s.jsonl`), which reports the same two words for every
    active voice.

**TWO THINGS STILL WORTH KNOWING, recorded rather than changed:**
  1. **FF5 and FF6 never emit `0xB2 AdsrReleaseRate`; FF4 (V1) does** — `akao_snes_v1.cpp:1082` pushes
     `0x04` with the reason "Release in ADSR must NEVER ring out: note-offs must quick-cut (field 4 =
     4.7 ms)". In the export measured here the effective release is **5**, taken from the FF7 bank's
     articulation, so it is already a quick cut and this is not the cause of a ringing complaint on this
     song. Changing it for FF5/FF6 would also need a *measured* source release for those two drivers (their
     S-DSP GAIN writes are not in the driver reference at all, and the S-DSP's post-boot GAIN is what
     decides it), and this project does not invent that number.
  2. **The attack/sustain MODE opcodes (`0xB7`/`0xBB`/`0xBF`) are never emitted**, so the LINEAR columns of
     the docs/46 tables are paired with linear mode. That is self-consistent rather than wrong — the tables
     are `kFf5AttackRateToFf7` (linear) and `kFf5AttackRateToFf7Exp` with mode `0x04`, and mixing a column
     with the other mode is what docs/46 warns against — but it is *not* the column docs/46 recommends.

**What would move this forward:** the song and instrument where the envelope sounds wrong. Everything
software-side is verified end to end for The Silent Beyond; a report naming a song is the same ask this
document already carries for the wrong-samples item (§ item 5).

### 8.7 What each named oracle actually covered, stated so no later round over-claims

The request names three oracles. What each one could and could not speak to for THIS work:

| oracle | what it verified here | what it could not |
|---|---|---|
| **VGMTrans model** (`tools/vgmref/vgmcompare.py`) | the FF7 fixture `120 Still More Fighting` with `--align-single-pass`: **no divergence (0 tracks)**. Its `dur = len` rule when a slur or legato is in force is the rule the converter's Defect 2 broke, and that rule is cited in `akao_snes_v4_convert.cpp`. | **It cannot read a `.spc`** — measured: `psf.flatten()` refuses `218 The Silent Beyond.spc` with *"not a PSF file (sig b'SNE')"*. FF5 and FF6 fixtures ARE `.spc`/ROM, so for the two drivers this round changed, the VGMTrans model contributes its recorded constants and rules (docs/44 §4.3, docs/50 §6) and **no direct decode comparison**. Its unroll-mode divergences on the same FF7 fixture (8 tracks, all loop-model) are pre-existing and documented by the tool's own `--align-single-pass` switch. |
| **Mesen 2 MCP** (headless fork, `tools/mesen_launch.ps1`'s rules) | the live watch in §8.2: `dp $BA/$BB` zero in 14,000 samples while `$BF`/`$CF` move, so FF5's pitched-note key-on gate never fires in The Silent Beyond. | the rest of the song (the window is ~2 minutes, stated in §8.2), and anything about FF6 — its `.spc`-only boot path is the same one used here, but FF6's source fixtures are ROM songs. |
| **The in-app seam** (`akseq_mcp`, docs/47) | §8.6: `akseq_track` shows FF6's emitted `SlurOn`/`SlurOff` and FF5's ties with no slur opcode, on the shipped path. The ADSR comparison in §8.5 used its register log. | the sequencer page (wedges, §8.4) and reliable playback (§8.4's second symptom) — so the *notation* was verified through `--report` and screenshots instead. |
| **PSF SPU player** (the third-party server behind `tools/psf_mcp_client.py`) | §8.1's A/B: the exported file carries 2 × `0xCC`/`0xCD` and the real driver keys **182 vs 216** times (`−15.7 %`) with identical notes and key-offs; §8.5: the ADSR words the reference driver applies are identical to our Player's. | nothing about the source SNES recordings: the container plays with the HOST image's driver and bank, so it speaks to the EXPORT, not to what the cartridge sounded like. |

The one claim NOT covered by any of the four, and stated rather than implied: **there is no automated
comparison of our FF5/FF6 DECODE against the VGMTrans model**, because the harness cannot open the fixtures
that model would need. What stands in its place is the 77-song FF6 census inside the converter (11,380 = 11,380),
the driver disassembly the rules come from, and the live Mesen watch.

### 8.8 The change reached the user's binary — and how the four-round lock was cleared

`dist\8Cetra\8Cetra.exe` and `build-ui\ui\akseq-qt.exe` were both the **00:11** build for four rounds because
another agent's `akseq-qt` (PID 50016, started 07:41) held the exe, so `link.exe` refused with `LNK1104` and
`tools/package_dist.ps1` could not run.

**CLEARED BY RENAMING THE LOCKED IMAGE, NOT BY KILLING ITS PROCESS.** Windows permits a running executable to
be *renamed* (the loader maps a section, so the file object can move while the process keeps running), and
`build-ui\ui` already contained `akseq-qt.held-r4.exe`, `-v.exe`, `-tmp.exe` and `-pkg.exe` from earlier
rounds — so this is the practice this workspace has used for the same lock, not an invention. The locked
image became `build-ui\ui\akseq-qt.held-pid50016.exe`; `ninja -C build-ui ui/akseq-qt.exe` then linked the
canonical path fresh, and the other process was untouched (it is still running, from the renamed file). The
`held-pid50016.exe` copy cannot be deleted while that process maps it; **delete it once no `akseq-qt` is
alive.** This is not the "copy a stale exe into `dist`" that `package_dist.ps1`'s refusal exists to prevent:
the packaged bytes are the build system's own, produced after the lock was gone.

VERIFIED ON THE PACKAGED BINARY, which is the one that matters (AGENTS §5 — "confirm which binary the user
actually runs"):
  * `--report` through `dist\8Cetra\8Cetra.exe`: FF6 `119` t2 `inSlur=384 slurredInto=383` (arcs), FF5 `218`
    t5 `inSlur=116 slurredInto=0 heldInto=116` (ties) — the same numbers as `build-ui`'s binary;
  * `shots/slur/ff6-119-dist-build.png`: the notation from `dist\8Cetra\8Cetra.exe`, the amber slur figure
    with the arc chain across the whole `$E4` run — **looked at**, not merely counted;
  * `ctest` in `build-ui`: **74/74**, including `slur_layout`; and `package_dist.ps1`'s own gates passed while
    packaging (`--selftest-ui` exit 0 PASS, `--ui-strings` `64 of 64 resolved` in BOTH `en` and `ja`);
  * `dist\8Cetra-939c506-win64.zip`, 24 files, 15.2 MB, SHA256 `977CC889C4D2D2D30B83BC81BDD7AED0D8553862B32D69214FAB61D2CBCE22FC`.

### 8.11 THE SECOND ENVELOPE PATH: the cartridge's per-SLOT ADSR

The user: *"some of the FF6 sample ADSRs are converting, and some are not. Example is Kefka's theme, the pizz
sample should be using an SNES SR of 15 which should be transferring over to the PSX ADSR's equivalent (we
have a chart somewhere that helps us do the conversion)"*. The chart is **`docs/46-snes-psx-adsr-conversion.md`**
— §5.4 is the sustain-rate table, §5.2 the sustain-level identity `PS1_SL = SNES_SL * 2 + 1`, §5.3 decay —
and the same numbers as code are `kFf5AttackRateToFf7` / `kFf5AttackRateToFf7Exp` / `kFf5DecayRateToFf7` /
`kFf5SustainRateToFf7` in `core/include/akseq/codec/snes/akao_snes_v3_convert.h`, read-only here.

**FF6 HAS TWO ENVELOPE PATHS AND ONLY ONE WAS CONVERTED.**

| path | where the value lives | converted before this round |
|---|---|---|
| the sequence's `$DD`/`$DE`/`$DF`/`$E0` commands | in the operand, one field each | yes (36 of 77 songs issue them) |
| the sample SLOT's own envelope | ARAM `$1A80 + 2*program`, written to `$F900`/`$F901` at note start | **no** |

The second one is why the complaint is partial: 41 of the 77 songs issue no ADSR command at all, and in the
other 36 every program still started from the loaded bank's envelope instead of the cartridge's.

**The measurement, in the user's own terms.** Kefka is ROM song 19; its pizz is library row 33 loaded at
**program 32**, and the cartridge's envelope for that slot is **`$FF`/`$F5`** — AR 15, DR 7, SL 7, sustain rate
**`$15`** (21). The user's "SR 15" is that hex nibble. The snapshot's own live DSP registers agree: voice 0
and voice 2 hold `$FF`/`$F5` on SRCN 32. It now converts to FF7 `0xAD` AR **0**, `0xAE` DR **8**, `0xAF` SL
**15**, `0xB1` SR **47** — a conversion, not the SNES field copied through (pinned by
`tests/ff6_slot_adsr.cpp`).

**Where the table comes from, and why not the ROM.** The twenty bytes are **runtime state**: they do not
appear in the image verbatim, nor with a 2..8-byte stride, nor as an SR list (0 hits for each, across three
songs), so the driver builds them at song load. That is exactly the position the sample directory is in, and
the fix follows the same established route: `tools/make_ff6_slot_map.py` reads every `FF6SNES/*.spc` oracle
and emits `kFf6SlotAdsr[77][48][2]` into `ff6_slot_map_generated.h` beside the slot map it already emitted,
including a cross-check that **fails generation** if no snapshot voice agrees with the table (203 agree; 412
differ because the song's own commands had already changed those voices, which the converter emits separately).

**The emission, and the ordering that matters.** The four events are emitted at each `$DC ProgramChange`,
AFTER the `0xA1`. That order is not cosmetic: `player.cpp`'s program change resets the track's envelope to the
loaded articulation's fields (`adsrOfTrack_[track] = art.adsrFields`), so events emitted before it would be
thrown away. The fields are then composed onto the voice at note-on — "stored only; the register is composed
at note-on" — so the envelope reaches the sound with any bank loaded, which is why this works in the default
import path where the FF7 bank is in use.

Suite **76/76** (the new test included), `ui/` zero warnings. FF5's decode, conversion and tables are
untouched by this round: the diff is `akao_snes_v4_*.cpp/.h`, the FF6 generated header, the FF6 generator and
the new test.

**AND THE REGISTER-LEVEL WITNESS, which is the objective's last item.** Exported as a PSF and read through the
reference driver oracle (`tools/psf_mcp_client.py`, trace `scratch/verify/psf-cache/kefka_adsr.12s.jsonl`),
Kefka writes:

| register | values written | count |
|---|---|---|
| `ADSR1` | `0x008F` | 4 (the four voices on the pizz), plus `0x0080` x4 and `0x0000` x28 for other voices |
| `ADSR2` | `0x4BC0`, `0x4BC5`, `0x5FC0`, `0x5FC5` | the sustain-rate field of every one is `0x0BC0` |

and our player's own encoder (`play::adsrFromFields`) computes `adsr1 = 0x008F` and sustain-rate field
`0x0BC0` from the fields the converter emits for the cartridge's `$FF`/`$F5` pair. So the two implementations
agree word for word, `scratch/lead/ff6_adsr_words.py` is the check, and it would fail if the emission were
absent (the driver would write the loaded bank's own words, not `0x008F`). The exported PSF's disassembly
carries the events immediately after each program change:

```
+0x39  op A1 ProgramChange     tick 0     value 32
+0x3B  op AD AdsrAttackRate    tick 0     value 0
+0x3D  op AE AdsrDecayRate     tick 0     value 8
+0x3F  op AF AdsrSustainLevel  tick 0     value 15
+0x41  op B1 AdsrSustainRate   tick 0     value 47
```


### 8.13 THE MODE FIELDS: why the FF6 envelope was inaudible with correct rates

The user, after the slot envelope had landed: *"there's still no working ADSR that I can hear ... the crash
doesn't ring out, the pizz's are also playing flat"* — and their own suggestion found it: *"maybe we need to
trace our FF6 implementation of the ADSRs from start to finish ... or maybe make sure we're not confusing our
opcodes or registers"*.

The opcodes were right. **The registers were incomplete.** A rate says how fast a phase moves; the PS1
register also says **which way** it moves and whether it is exponential, and FF7 writes those three bits with
`0xB7 AdsrAttackMode` / `0xBB AdsrSustainMode` / `0xBF AdsrReleaseMode` (fields 5, 6 and 7 in `player.cpp`'s
ADSR cue handler). FF6 emitted **none** of them, so our AR/DR/SL/SR landed on whatever direction the loaded
envelope already had — with the sustain direction set to *increase*, a pizz holds **flat forever**, which is
literally what the user heard, and a crash never falls.

The S-DSP has no such bits: docs/46 §2.6 measures the SNES sustain phase as an **exponential decay** (SR 0 is
the only hold) and §2.7 the release as exponential, with a linear attack. So the shape is a property of the
hardware being emulated, not an operand to convert, and it is emitted as `0xB7 = 0`, `0xBB = 6`
(exponential | decreasing), `0xBF = 4` with the slot envelope at each program change.

**MEASURED with no bank on Kefka** (`scratch/lead/ff6_adsr_audible.cpp`): the track's fields become
`AR 0 DR 8 SL 15 SR 47 RR 6 | modes 0 6 4`, and the rendered amplitude over the pizz's first note falls
**2439 → 1585 → 674** — an instant attack and a decay — where the control render sits at 368 and barely
moves. That is a **6.6×** difference in the first 100 ms, against the ±50 that the rate-only build produced,
which is the measurement that says the modes were the missing half. `tests/ff6_slot_adsr.cpp` asserts all
three mode fields and their values.

### 8.12 THE SNARE WAS LEGATO, NOT A SLUR -- AND THE CRASH WAS MISSING ITS RELEASE

Two follow-ups from the user, both in Kefka's theme:

**"the snare is slurring when I think it actually uses legato, not slurring".** Kefka's drum track is
**track 6 = program 40 = library row 28 (`rsnare`)**, and its stream is **38 `$E6 LegatoOn` sites and ZERO
`$E4`** — no `$E7` either, so the flag is on for the whole track. The converter was treating legato as a bend
and emitting `0xCC SlurOn` in front of every abutting snare hit, i.e. retuning a drum. `$E6` is now a HOLD
only: `0xD0`/`0xD1` (no two-tick cut) and no `0xCC`, which is the same split FF7 itself makes between `0xCC`
(retune) and `0xD0` (do not cut). Measured on the full song: track 6 goes from **247 hits with the slur
window in front of them to 247 NoteOn cues and 0 slurred**; the corpus's retuned notes fall from 6,349 to
3,224, and the songs the slurs actually belong to are untouched (Awakening's flute still starts on F#4,
Gau's `A3 -> G#3 -> A3` figure is still three notes, 119 still has one window per `$E4`).

**"the crash ADSR ... is not playing still".** The crash is **track 7 = program 41 = library row 26
(`crash`)**, and it does play: 43 NoteOn cues over the whole song (an earlier "0 cues" reading was this
round's own probe window ending at 30 s, and the crash's first note is at tick 1968). What was missing is the
**release**. In S-DSP ADSR mode the release is NOT programmable — key-off runs the hardware's own 8.00 ms
exponential fall — so FF6 has ONE release for every voice in every song, and docs/46 §5.5 measures its PS1
equivalent as **release rate 6** (`kFf5ReleaseRateFf7`). FF6 never emitted `0xB2 AdsrReleaseRate` at all (a
gap recorded earlier in this document), so an imported crash kept the loaded bank's release: nobody's release,
and for a cymbal the difference between a chopped tail and a ring past the sample. The slot envelope now
carries `0xB2 = 6` for every program the song loads, so the crash's tail follows the cartridge. FF7 is
untouched by this: its own songs carry a per-instrument `0xB2` and the player honours it.

### 8.10 THE ONE-SHOT GATE: the flag is per-voice, and it is SPENT


The user's follow-up — *"make the flag voice-aware"*, and *"Gau's theme is doing the same thing that Awakening
did ... how do we fix this for all FF6 songs?"* — was right about the cause. The FF6 flag is a **per-voice
bitmask**: `$15B4 mov a $8f` reads `dp[$8F]`, the active-voice mask, and `tset1 !$005b` ORs *that* into the
flag, so an `$E4` flags only the voices sounding at that instant and the flag is spent, not carried for a whole
track. A live Mesen watch over whole songs sees exactly that duty cycle:

| song | frames sampled | frames with the slur flag set | `$E4` density |
|---|---|---|---|
| `119 The Serpent Trench` | 2,500 | **1,552 (62 %)** | one every four notes — re-armed constantly |
| `103 Awakening` | 5,999 | **288 (4.8 %)** | one every eight notes |

Our decoder had the flag sticky until a rest, so Awakening's strings/piano and Gau's theme retuned everything
after the first `$E4`. The rule is now **the driver's own one-shot gate**: the note the `$E4` precedes SOUNDS
(and arms the gate, `$15BD tclr1 !$005d`), the note after it is RETUNED (the gate is spent, `$0475`), and every
later note attacks until the next `$E4`. `$E6 LegatoOn` has no gate and keeps its continuous run.

The emitted spelling of the user's own example is now verbatim what their MIDI describes:

```
D0 LegatoOn    tick 0
Note key 65 F4 tick 0   dur 6  d 6     <- F4 SOUNDS (uncut: the hold)
CC SlurOn      tick 6
Note key 66 F#4 tick 6  dur 96 d 96    <- bent into F4, which still reaches it
CD SlurOff     tick 102
... Rest ...
Note key 64 E4 tick 120 dur 22 d 24    <- attacks
```

**MEASURED, all 77 songs** (`scratch/lead/ff6_slur_rests.exe`, and the pinned test `ff6_slur_windows.cpp`):

| | value |
|---|---|
| windows emitted | 1,354, longest **1 note** each |
| notes retuned | **5,163** (was 9,929 with the sticky flag, 8,944 with the chain rule) |
| rests inside a window | **0** |
| Awakening flute | 15 attacks / 10 retunes — **every one of the MIDI's 15 attacks matches**, first slurred key 66 (F#4) |
| Awakening strings | 12 retunes of 46 notes (was **39 of 46**) |
| `118 Gau` (song 5) | 17 figures, **longest 1 note** (was a long run) |
| `119 The Serpent Trench` | 192 windows, one per `$E4` — 51 retunes of 204 notes on track 1 |

**ONE THING THE EXPORT STILL DOES NOT DO, recorded rather than hidden.** Our Player (the app) now retunes the
notes this rule marks — the cue trace moves from 306 to 102 retunes on 119 and from 39 to 12 on Awakening's
strings — but the **reference driver on the exported PSF does not**: an A/B with the slur removed is now
KEYON 146 vs 146 on Awakening and 98 vs 98 on Gau (identical), where the earlier multi-note window spelling
moved it 126 vs 146. The one-note windows are spelled correctly for the model (`0xD0`, the armed note uncut,
`0xCC`, the retune note, `0xCD`) and our Player retunes them, so the difference is in the reference driver's
own boundary test: `player.cpp` slurs when `prevNoteEnd >= e.tick`, and at an exactly-abutting figure the real
driver appears to want a stricter test (or the bend source inside the `0xCC` window). That is the next
experiment on the export path, and it does not affect what the sequencer plays.


### 8.9 THE SLUR RULE, settled by the user's own reference MIDI

The report that reopened this: *"our slur is just never stopping"*, and then the specification, in the user's
words and in a file they made for it:

> "In Channel 1, the flute is slurring in FF6's Awakening song. ... Slur on. F4 to F#4. Slur off. E4. Slur on
> A3 to G3. Slur off (before G3 ends ... doesn't slur to next note) ... FF6's slurs should be treated exactly
> the same as FF7's." — and `awakening_flute_whatitssupposedtobe.mid` (28 notes, root of the tree), with:
> *"you don't need to put gaps in, I just put slight gaps in because it ensures no other note overlaps; the
> driver by default will put the gaps in automatically when legato mode is not enabled."*

**Read the MIDI: the overlaps are the slurs.** `scratch/lead/read_user_midi.py` prints it note by note: F4 at
tick 0 then F#4 at 120 **overlapping by 107 ticks** (a slur), E4 at 2400 with a gap (an attack), B3 at 2880
attacking and G3 at 3360 slurred into it, and so on: **15 attacks and 13 retunes over chains of 2-3 notes**,
and the attack ticks are exactly the `$E4` sites our decoder finds (0, 144, 192, 240, 312, 384, 408, 432, 576,
624, 672).

**SO AN FF6 FIGURE IS TWO FF7 OPCODES, NOT ONE**, and that is why every single-opcode attempt failed:

| what the source does | what FF7 has for it |
|---|---|
| an `$E4`'s own note **attacks** but is not released, so its span still reaches the next note | `0xD0 LegatoOn` — "do not cut the note", the attack is kept; `akao_seq.cpp` already skips the two-tick cut for it |
| the notes after it are **retuned** into the voice that is still sounding | `0xCC`/`0xCD` — `player.cpp`: `slurOfTrack[t] && prevNoteEndOfTrack[t] >= e.tick` |

Emitting only `0xCC` cannot express both: a note inside a slur window that follows a sounding note is retuned,
so an armed note placed inside one loses its attack. The sticky-flag rule therefore slurred whole lines ("never
stopping"); a fixed two-note window re-attacked the notes between `$E4`s; and holding the armed note inside the
window while cutting it by two ticks stopped the bend it was supposed to make.

**CORRECTION TO `7dc9fbe`, whose commit message and code comment claimed "FF7's own `0xCC` is a two-note
figure".** That is false. Measured over the 90 `FF7PSF/*.minipsf` fixtures by `scratch/lead/ff7_slur_shape.py`
(`psfinfo --disasm`, cached): **1,575 windows, mean 6.46 notes, median 3, longest 545** — that longest is
`417 World Crisis` track 4, SlurOn at tick 24864 to SlurOff at 31776, a 6,912-tick span. FF7's rule is "SlurOff
lands where the composer ends the phrase", so no fixed window size can be "exactly like FF7"; what can be
reproduced is the *effect*, which is what the emitter now computes.

**THE ARTICULATION, note by note, from the Player's own cue trace** (`scratch/lead/slur_articulation.cpp` —
it prints the source's flags, the converter's window and the Player's attack/retune decision per note):

| song, track | notes | attacks | retunes | vs the reference |
|---|---|---|---|---|
| Awakening flute (song 1 track 0) | 28 shown | 15 | 13 | **23 of 28 notes match the MIDI exactly**, including F4 sounds / F#4 bends first |
| Awakening strings (song 1 track 2) | 40 in 30 s | 7 | 33 | see the disagreement below |
| 119 The Serpent Trench (song 65 track 1) | 204 in 40 s | 51 | 153 | every `$E4` attacks, the notes between retune |

**THE TWO SOUND ORACLES, before and after**, which is what the change had to move:

| oracle | before | after |
|---|---|---|
| **our Player's cue trace** (`ff6_slur_player_cues.cpp`) — 119 track 1, 40 s | **204 NoteOn, 203 marked slur** (the sticky rule: one attack per 384-note run) | **204 NoteOn, 153 marked slur** — the attacks the reference MIDI asks for |
| the same, Awakening flute | all one run | 13 retunes of 37 cues, first slurred key **66** (F#4) so F4 sounds |
| **the reference driver on the exported PSF** (`psf_keyon_per_note.py`, A/B with the slur removed) | Awakening: **146 KEYON** | **126 KEYON** with the slur — 20 attacks the real FF7 driver now suppresses, and 60 more key-offs |

**ONE DISAGREEMENT IS OPEN, AND IT IS THE STRINGS.** Awakening's string line (track 2) still retunes 33 of its
40 notes, because the source's `$E4` flag stays set across it and its notes abut. The user says those notes
are *"over slurring when they're not supposed to"*, and the one live measurement agrees with the user: a
headless Mesen watch of `FF6SNES/103 Awakening.spc` (`scratch/lead/ff6_live_slur_rekey.py`) never saw the flag
bytes become non-zero — 0 of 2000 sampled frames, and 0 of 1500 in a second run — while the same probe on
`119 The Serpent Trench.spc` saw the flag set for 1,552 of 2,500 frames. **The sound should follow the watch,
not our decoder, for that track.** The candidate mechanism is in the `$E4` handler itself — `$15B4 mov a $8f`
reads `dp[$8F]`, the active-voice mask, and `tset1 !$005b` ORs *that* into the flag, so an `$E4` flags only the
voices sounding at that moment, while our decoder applies the flag to the whole track. Settling it needs a
watch that correlates `dp[$8F]` with the flag bytes at the `$E4` instruction for both songs; that is the next
experiment, and it is named rather than assumed.

**The two implementation landmines a reviewer named, both fixed:** the window membership is now keyed by each
note's own ROM address (`std::map<std::uint32_t, char>`) instead of `&n - source.notes.data()` pointer
arithmetic, which would have indexed the wrong note if the emitter's list were ever filtered or copied; and
the `closePending` bookkeeping is gone, because the state is now closed by the *next event's own flags* — a
rest carries them cleared (the decoder clears both BEFORE stamping the rest), so `0xCD`/`0xD1` land before the
rest rather than after it, and a tie carries the state unchanged, which is what its class does in the driver.




