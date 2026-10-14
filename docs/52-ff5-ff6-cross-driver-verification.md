# 52. FF5 + FF6 cross-driver verification record (Lead)

**Written 2026-10-13, during the consolidated FF5+FF6 accuracy round.** This is the LEAD's record: the
measurements taken independently of the two driver workstreams, so a claim in
[44](44-ff5-snes-akao-reference.md) or [49](49-ff6-snes-akao-reference.md) can be checked against a second
instrument rather than believed. It is deliberately about the two games at once, because the most useful
facts here are the DIFFERENCES between them.

Every number below came from two probes under `scratch/lead/` (gitignored, like the other workstream
probes). Their reproduction recipe is [section 6](#6-reproducing-every-number-here); the figures are
repeated here because a probe in a gitignored directory is not a citation.

---

## 1. What each ROM import actually builds (the "entire game sample library" report)

The user's report: *"imported roms are only importing sample libraries from the songs that are opened, and
NOT for the entire game like it should be."*

`akaoSnesBankForImport(driver, rom, {}, title, &detail)` is the call the import path makes, so the census
drives exactly that — once per song, for every song in both games.

| game | songs | library rows | articulations per song | SPU-ADPCM bytes per song |
|---|---|---|---|---|
| FF5 BEFORE | 67 | 40 | **9-15** (mean ~13) | 34,128 - 78,864 |
| FF5 AFTER | 67 | 40 | **40-42, every song** | **236,336, every song** |
| FF6 (unchanged) | 77 | 71 | **71, every song** | **413,504, every song** |

FF5 with NO song title (the whole-cartridge path) builds **40 articulations / 236,336 bytes**, which was the
measurable target and is now what every one of the 67 songs builds. The 40-42 range AFTER is the design, not
a leak: `buildFf5BankForImport` appends a TUNING COPY for a slot whose tuning differs from the first slot
holding the same sample, and a copy shares its `spuStart`, so the sample BYTES are identical across all 67
songs while the articulation count can exceed the row count by the copies (6 songs: indices 1, 4, 14, 27, 62,
66). That is why the durable gate (`tests/snes_library_scope.cpp`) asserts two things rather than one —
bytes equal to the whole-cartridge bank, and articulation count at least the library's rows.

**So the report is CONFIRMED for FF5 and REFUTED at the bank level for FF6.** The FF6 bank already carries
the entire 71-sample library for every song; what is per-song is the PROGRAM MAP ("13 of 128 program(s)
mapped through the PER-SONG slot table for '316 The Prelude'"), and that per-song map is correct by
construction — slot 33 holds 24 different samples across the corpus (docs/49 section 10A). The FF6 half of
the report therefore needs the *surface* checked (which rows the mapping modal offers, which instruments the
app lists), not the bank.

**Consequence the reader must not mistake for a defect:** the whole-game FF5 library is 236,336 bytes and
FF6's is 413,504, against a Super Famicom ARAM of 64 KiB. Both are "over budget" against the SOURCE machine,
and that is the honest number: the target here is the FF7 driver's 512 KiB SPU RAM, and the ARAM readout
(see [section 5](#5-the-aram-readout)) must say which budget it is quoting. Capping the library to fit 64 KiB
would re-introduce exactly the per-song subset the user reported.

Both builders report their own transcode, and the wording is worth keeping: *"resampled 15 of 40 sample(s)
from 32000 Hz to 44100 Hz"* (FF5) and *"resampled 71 of 71 sample(s)"* (FF6). Neither bank copies cartridge
bytes verbatim; `core/include/akseq/play/akao_bank.h` claimed otherwise for FF5 until commit `301a8e3`.

---

## 2. Loop seams: the "sample loops are clicking" report, measured

A click at a loop point is a step the waveform did not have. The probe decodes the BUILT bank's own SPU-ADPCM
back to PCM with the hardware's flag semantics (`chip::spu::decodeBlock`), finds the loop-start block and the
End|Repeat block, and measures

```
seam  = |pcm[loopStart] - pcm[N-1]|          (the step the hardware takes when it wraps)
ratio = seam / median(|pcm[i] - pcm[i-1]|)   (that step against the waveform's own step)
```

`ratio >= 4` is called a click; the ratio is the number to quote, the threshold is only a convention.

| measurement | looped articulations | ratio >= 4 | worst |
|---|---|---|---|
| FF5 built bank BEFORE | 28 | **10 (36%)** | 112x |
| FF5 built bank AFTER (budgeted search) | 28 | **4 (14%)** | — |
| FF5 built bank (uncapped search, NOT shipped) | 28 | **3 (11%)** | — |
| FF5 CARTRIDGE BRR, same rows, library's own loop offset | 25 | **2 (7%)** | 5.5x |
| FF6 built bank BEFORE | 44 | **21 (48%)** | 30x |
| FF6 built bank AFTER | 44 | **3 (7%)** | — |
| FF6 CARTRIDGE BRR, same rows | 43 | **3 (7%)** | — |

**This is the sentence that matters: our transcode turned ~7% of clean cartridge loops into ~36-48% clicking
loops, and after the fix FF5 is at 14% and FF6 is at exactly the cartridge's own 7%.** The cartridge control
is on the SAME rows with the SAME metric, so the metric discriminates and the cause was ours, not the
source's.

The mechanism is visible in the code and matches the numbers: `resamplePcm` lands the loop in the 44.1 kHz
domain and then the loop START was rounded to the nearest PSX block (`(outLoop + 14) / 28`), up to ±14 output
samples (~0.3 ms) away from the source's loop phase, while the loop END is the stream's last block — so the
wrap step was decided by luck. `loopErrorCents` measured the resulting LENGTH error and folded it into
`fineTuneCents` as a pitch correction; it never touched the seam. Two source rows (FF5 rows 3 and 18) are
discontinuous in the cartridge itself.

THE FIX AND ITS PRICE, because the price is the interesting part. The shared helper
`chooseLoopStartBlock` searches ±6 blocks for the candidate with the smallest wrap step. Moving the start
moves the loop LENGTH (the END is fixed), which moves the pitch correction, which retunes the WHOLE voice
including its attack — measured uncapped, that reached **107 cents** on one FF6 row, i.e. a click traded for a
semitone of detune, which is the user's other complaint. So the search is BUDGETED: a candidate is admissible
only if the correction IT implies is within **25 cents** of what the old nearest-block start would have given,
and a row with no admissible clean start keeps its click, counted and named in the bank's own report line
(FF6 `316 The Prelude`: 5 such rows). Uncapped, FF5 reaches 3 of 28 with corrections up to 57 cents; budgeted
it is 4 of 28 with the worst correction at 22 cents. FF6: uncapped 4 of 44, budgeted 3 of 44, worst
correction 23.4 cents (uncapped -107). The budget was also measured to be evaluated on the SAME quantity the
builder applies, PER CANDIDATE: an earlier version passed one rounded ideal instead of the period, let rows
through at 69 and 54 cents, and read 4 of 44 instead of 3 — the difference between a rule that protects the
tuning and one that only looks like it does.

---

## 3. Loop flags: the library's `hasLoop` against the cartridge's own BRR bit

A loop is only a loop if the BRR end block's Loop bit is set; `hasLoop` in the generated library is the
extractor's reading of the DSP directory instead. Where they disagree, one side is wrong.

| game | ROM rows | library says looped | cartridge flag says looped | disagree |
|---|---|---|---|---|
| FF5 | 40 | 28 | 28 | **0** |
| FF6 | 71 | 44 | 48 | **6** |

FF6's six: rows **0, 1, 2, 5, 6** are marked one-shot in the library while their end block HAS the loop bit
(they are 36/36/36/18/18 bytes = the tiny boot samples), and row **41** is marked looped with
`loopOffset 1125` of `lengthBytes 1233` while its end block has NO loop bit. The two directions have
different audible consequences: the first group plays once for us and loops on hardware (or vice versa,
depending on which side the DSP's repeat-address register follows), and row 41 **sustains forever for us and
stops on the cartridge** — the "note that never ends" shape. FF5's zero is the comparison that says this is
not an inherent limit of the method.

---

## 4. The opcode census: what the corpus carries and what we emit

`tools/ff5tempo` and `tools/ff6census` measure one driver each; this census is the cross-driver view, and it
comes from the converters' OWN ledgers (`Ff5ConvertCensus::commandCounts`, `Ff6ConvertCensus::commandCounts`)
rather than a second walker, so it can be compared with what the emitters produce.

| | FF5 (V3) | FF6 (V4) |
|---|---|---|
| songs converted | 67 / 67 | 77 / 77 |
| distinct SOURCE commands | 44 | 46 |
| source command occurrences | 17,051 | 36,971 |
| distinct EMITTED opcodes | 188 | 174 |
| emitted events | 66,198 | 104,597 |
| operand-width mismatches | **0** | **0** |
| opcodes missing from the table | **0** | **0** |
| ticks: total vs emitted | 2,183,765 == 2,183,765 | 3,057,790 == 3,057,790 |
| undecomposable notes | 0 | 0 |

**One number in that table is a defect report on its own: `worstLfoErrorCents = 3072.34`** over FF6's 300
converted vibratos and 24 tremolos. 3072 cents is 2.56 octaves — a factor of ~5.9 in frequency — which is
the same order as the 5.46 Hz-vs-law discrepancy `scratch/ff6/FF6-STATUS.md` section 3a records. The
converter's own ledger says the rule it implements (docs/50 section 2.1) is off by more than a factor of
five for the worst song, where a correct rule would report a handful of cents. This is what settles
item 3 of the FF6 work: not a re-derivation of the law from the census's site list, but the ledger the
shipping code already keeps.

Two differences between the emitters worth a reader's attention, both needing a measurement rather than an
assumption:

* **`0xA3 Volume`: FF6 emits 4,808 of them over 77 songs; FF5 emits ONE over 67 songs.** Either FF5's
  volume command is being carried by `0xA8 Expression` (1,865) instead, or FF5's driver sets its volume
  another way. The FF4 (V1) volume law and `docs/10` section 10.3 are the reference where the incremental
  answer lives.
* **`0xA5 Octave`: FF5 emits 10,649.** That is a third of all FF5 commands, so it is worth checking against
  the source's octave-command count (docs/44 records `$E5`/`$E6` counts) before it is called correct.

Two absences that are NOT defects, recorded so nobody "fixes" them: FF6 emits no `0xA0 End` (the encoder
guarantees the AKAO terminator on every track, `akao_encode.cpp` ~775) and no `0xC8`/`0xC9` (its converter
represents a loop as track metadata — `Track::loops/loopPoint/loopEnd`, `akao_snes_v4_convert.cpp` ~586-601
and ~949-969 — which `player.cpp` ~450-520 honours). FF5 emits both an End and the loop opcodes. What
remains an open question for FF6 is functional: whether an EXPORTED PSF loops at the cartridge's loop point,
because the metadata is the editor's channel and the export path needs its own evidence.

---

## 5. The ARAM readout

The user's report: *"The ARAM target at the top right of the UI is not for the entire sample library, it is
only to show the estimated RAM usage of the currently loaded SONG."*

Section 1 is the mechanism behind it: the FF5/FF6 bank became game-wide, so the ARAM figure would have become
the LIBRARY's bytes, because `MainWindow::aramFigures()` read the loaded bank. The ARAM work is owned
separately from both drivers.

**⚠ ONE DEFECT, THEN A WRONG FIX, THEN THE USER'S CORRECTION — the sequence matters.** The real, confirmed
defect was the SECOND one below (three derivations); on top of it this round also moved the LIMIT to the
song's SOURCE driver and counted the whole imported library as USED. The user rejected both of those:

* *"The purpose of the ARAM output is to show the maximum of the current driver. Because FF7 is the only
  current OUTPUT driver, 512K must be used. In the future when we have SNES output drivers, THEN we will use
  64K."*
* *"the amount of RAM used for the samples used in that song only ... samples may swap in and out at any time
  based on what the musician uses from the master sound library, the usage should be re-evaluated if that's
  the case"*, and *"anything used at that time and not the unused samples in the song."*

So the settled rule is: **LIMIT = the current output driver's maximum (512 KiB today, `runningDriver()`);
USED = the loaded song's live working set** — the samples this song's programs select, resolved through the
bank's own program map on every refresh, plus `seq_.size`, the driver runtime and the echo buffer for the
selected reverb preset. FF7 is the case where the two coincide, because it loads its whole bank per song.

Two defects were fixed here, and both were invisible to the whole suite:

* `refreshSongPanel` derived its own budget and its own used figure, so the pane and the Songs tab could quote
  two machines. One computation was claimed and three existed; now the tab copies `aramFigures()`.
* the sample term read the loaded bank. With the whole-library bank landed that meant an FF5 import reported
  the library's 236 KiB as one song's usage; measured now, `--rom FF5 --snes-song 0 --replace-bank` reads
  `53 KiB used of 512 KiB limit (songSamples 42 + opcodes 1 + driver 0 + echo 10)` where the `snes-aram
  samples:` line says the bank holds 236,336 B / 40 articulations and THIS SONG USES 42,576 B across 8
  articulations from 8 programs. FF6 song 0 reads `44 KiB / 512 KiB (9%)`: 32,864 B across 5 articulations
  out of a 421,376 B / 71-articulation library.

The same round found the FF6 hero card still reading `PS1 SPU` above the ARAM meter, because the FF6 id was
missing from a two-game test that listed `ff4` and `ff5`.

Restoring any of the three broken behaviours leaves the build, `ctest` and `--ui-strings` green, which is why
the `snes-aram` lines and the screenshots are the checks and why the wrong rule shipped for part of a round.
The full account, the before/after table and the rejected rule are in docs/34 ("The ARAM readout: the LOADED
SONG's working set, against the OUTPUT driver's maximum").


---

## 6. Reproducing every number here

Neither probe is committed: both live under `scratch/lead/`, which `.gitignore` excludes, like every other
workstream's probes in this repository. Nothing in this document depends on having them, but regenerating a
figure takes one compile and one run:

```powershell
. C:\AI_Work\Akao_Sequencer\tools\devshell.ps1
cd C:\AI_Work\Akao_Sequencer
cl /nologo /std:c++20 /EHsc /MD /O2 /I core\include scratch\lead\lead_census.cpp `
   /Fe:scratch\lead\lead_census.exe `
   /link build-ui\core\akseq_core.lib build-ui\_deps\zlib-build\zlibstatic.lib build-ui\core\src\chip\akseq_chip.lib

.\scratch\lead\lead_census.exe bank       # section 1 (67 FF5 + 77 FF6 rows)
.\scratch\lead\lead_census.exe seam ff5 - # section 2, FF5 whole-library bank
.\scratch\lead\lead_census.exe seam ff6 0 # section 2, FF6
.\scratch\lead\lead_census.exe seamsrc ff5  # section 2's cartridge control
.\scratch\lead\lead_census.exe loopflags ff6 # section 3

cl /nologo /std:c++20 /EHsc /MD /O2 /I core\include scratch\lead\opcode_census.cpp `
   /Fe:scratch\lead\opcode_census.exe `
   /link build-ui\core\akseq_core.lib build-ui\_deps\zlib-build\zlibstatic.lib build-ui\core\src\chip\akseq_chip.lib
.\scratch\lead\opcode_census.exe ff5 ff6    # section 4
```

`seam` needs no fixtures beyond the two ROMs the rest of the SNES work already uses
(`FF5SNES/Final Fantasy V (Japan).sfc`, `FF6SNES/Final Fantasy VI (Japan).sfc`); `bank` and `seam` on FF5
with no song title exercise the whole-cartridge path.

---

## 7. The durable gate

The two claims that were prose above are now a test, `tests/snes_library_scope.cpp` (registered in
`tests/CMakeLists.txt`, fixture-gated so it exits 3 and CTest reports SKIP without the ROMs). 14 checks:

* FF5: every one of the 67 songs' import banks holds the whole-cartridge bank's BYTES (236,336) and at least
  the library's row count — two assertions, because a per-slot tuning copy legitimately appends an
  articulation that shares its sample. Reverting the whole-library change fails this with 9-15 rows.
* FF5 and FF6: the bank may add at most four clicking loops over the CARTRIDGE's own count, with the
  cartridge's own count asserted as well so a broken source reading cannot make the comparison vacuous.
  Reverting the seam fix fails this (FF5 10 against a bound of 6).
* FF6: every one of the 77 songs' banks is 71 articulations / 413,504 bytes, identical.

Measured green on the fixed tree: `67 song(s) built; articulations 40..42 (library 40); 0 byte mismatch(es);
0 song(s) missing a library row`, `28 looped; wrap >= 4x on 4 of them; the cartridge's own BRR is 2`, and FF6
`44 looped; wrap >= 4x on 3 of them; the cartridge's own BRR is 3`.

## 8. What this record does NOT claim

**Still open when this was written**, listed so the record is not read as a completion claim: FF6's six
library rows that disagree with the cartridge's own BRR End|LOOP bit (rows 0, 1, 2, 5, 6, 41) and FF6's LFO
rate law (`worstLfoErrorCents = 3072.34` from the converter's own ledger) are both under measurement, as are
FF5's opcode-by-opcode pass, its mapping-modal tuning/output-driver work, and FF6's `$DB` scale. FF5's
standing "wrong octaves" octave/pin item has had its oracle killed by measurement — the snapshot DSP
registers used as an instantaneous-pitch reference were captured at a song transition — and that retraction
belongs in docs/44 with its evidence rather than being left looking merely unfinished.

* The seam metric is a step measure, not a listening test: it says the waveform takes a step many times its
  own typical step at the wrap. It cannot hear the SPU's Gaussian interpolation soften or fail to soften
  that step, and the `ratio >= 4` threshold is a convention rather than a measured audibility floor.
* The source control covers the rows the generated library marks looped. A row the library calls a one-shot
  is not measured on either side, so section 2 says nothing about one-shots played as loops (section 3 is
  where that class lives).
* FF4 and the FF7 bank were not measured: the two SNES drivers under change are the subject, and the FF7
  bank's own loops have a different provenance (a PSF image) that this probe does not open.

## 9. Round 2: what the user's own listening reports turned into

The user's reports are the highest-grade evidence in this repository — they hear the cartridge and we do not —
so the measurements their reports named are recorded here, including the one that was WRONG.

**The ADSR was never assigned.** Measured by the Lead's `lead_census adsr`: **1 distinct envelope across 40
FF5 articulations and across 71 FF6 ones**, because both builders assigned `ff4AdsrFields()` (FF4's neutral
envelope) to every articulation (`core/src/play/akao_bank.cpp`, then lines 2130 and 2537). The user gave the
reason it matters: *"FF4's ADSR was used as a form of declicking and marcatoing since it faded before a note
ended, but it relied on GAIN envelope. FF5 and FF6 are straight sample ADSR."*
* FF5 is FIXED the way the user directed. The envelope comes from the driver's own live per-slot table
  (`$1AC0`, exposed by the decoder as `Ff5Song::instruments.slotAdsr`, read from a SNAPSHOT — the driver's
  built state, not the cartridge image), converted field by field through
  [docs/46](46-snes-psx-adsr-conversion.md): attack §5.1's **Recommended Mode** (the exponential column, with
  AR 15 correctly the one linear/instant row), decay §5.3, sustain level §5.2, sustain rate §5.4 (exponential
  decrease except SR 0 = hold), and release §5.5's measured KOFF equivalent — **RR 6, Exponential, 7.94 ms
  against the SNES's hardwired 8.00 ms**. FF4's modes and its `0x04` GAIN release are gone, and rows a song
  does not load convert the driver's OWN default (`$1A80` = `$FF/$E0`) through the same tables. Measured:
  song 0 **5 distinct envelopes**, song 6 **4**, from 1.
* FF6 is RETRACTED and OPEN. An attempt read the table out of ROM at `0x051F90` (`$1A80` + the ARAM→ROM
  delta) and produced **54 plausible-looking pairs** — which was GARBAGE, and its author caught it an hour
  after the Lead committed it. The decisive test is **`ARAM == ROM + 0x050510`, byte for byte**: it holds for
  three FF6 tables known to be static (`$17D1`, `$178F`, `$18F9`) and FAILS for `$1A80`, because `$1A80` sits
  ABOVE the driver image's end at `$19B6` / ROM `0x051EB6`. The live cartridge reads `ff e0 ff e0 ...` there.
  So `$1A80` is built at runtime by code inside the image, and the route is to disassemble that
  initialisation path. The same warning applies to `$1A00`: FF6's "samples are misaligned" must be measured
  through the bank's own per-row quantities and a RENDERED pitch, never by reading ROM `$1A00` and calling it
  a tuning table. Recorded as R-6 in docs/49. **The ARAM==ROM test is now the standard any future table read
  must pass first.**

**Looped sequences were not looping.** Two defects, one per driver, both the same class — a loop the SOURCE
expresses by a means we did not translate:
* FF5 emitted a `0xC8` only for the source's `$F0`; a track that loops by the DRIVER's means (a backward
  `$FA`/`$F9`, decoded as `loopsForever` + `loopAddress`) was trimmed to one pass and closed with `End`.
  Measured over all 67 snapshots: tracks that loop **340 cartridge / 249 before / 372 after**; songs with
  FEWER looping tracks than the cartridge **27 of 67 → 3 of 67**; `0xCA LoopAgain` closes 0 → 294. Every track
  of "Tenderness in the Air" — one of the songs the user names — was in that class.
* FF6's converter represents loops as per-track METADATA, which this engine honours but an exported AKAO
  sequence does not: an encoded PSF loops only through an in-stream `0xC8`..`0xC9` pair, and the FF6
  converter emits **0 in-stream Loop events across 458 metadata-looping tracks in 61 songs**, while FF5's
  emits 498 `0xC8` + 1,611 `0xC9`. A PSF exported from any looping FF6 song therefore plays once and stops.
  Measured and recorded as R-5 in docs/49; the fix is in progress.

**FF6's bank numbers moved with the loop-flag rule** (§3). The BRR END block's own LOOP bit decides WHETHER a
sample loops and the library decides WHERE — the directory cannot override the hardware's bit — so the bank
now reads **71 articulations / 48 looped / 23 one-shot / 421,376 bytes** (was 44 looped / 27 one-shot /
413,504) and agrees with the cartridge's own flag count exactly. Row 41's END header `0x05` (END=1, LOOP=0) is
the one that mattered: it sustained forever here and plays once on hardware.

**The ARAM readout** (§5) was ruled on by the user and is settled: the limit is the current OUTPUT driver's
maximum (512 KiB, FF7/PSX) and the used figure is the LOADED SONG's live working set — its samples resolved
through `AkoBank::articulationForProgram`, plus sequence, driver runtime and the selected reverb's buffer —
recomputed so re-mapping moves it, with the library total labelled beside it. FF7 keeps its own answer because
it loads its whole bank per song. The Lead's earlier reading (the whole library) is recorded as WRONG here and
in docs/34, because it was briefed that way and a round was built on it.
