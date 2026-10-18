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

**UPDATE 2026-10-18 — the six are settled per row, not per side.** The user reported the kick looping
("a percussive drum sample imported from FF6 looping (the kick) when it's not supposed to"), which was this
table's row 41 defect shipping. The final rule is `hasLoop = an interior directory loop point AND the
END-block LOOP bit`: the library is regenerated with it (**43 looped / 28 one-shot**; the hardware flag alone
would loop 48), the builder enforces the hardware bit as a veto, and the five resident SFX stay one-shot
deliberately (`FF5SNES/instruments.json` marks the byte-identical content one-shot, and wrapping their
pulse-train bodies is the ~670 Hz click the user reported). Row 41 is now a one-shot. The all-drums audit and
the two gates are in `docs/49` §**14.5aj-CORRECTION**.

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

**A PRE-EXISTING RED CHECK, BISECTED RATHER THAN ATTRIBUTED.** The verification bar's `--mml-spans` check fails
on the FF7 Prelude with `mml span tiling: overlaps=1143 gaps=0 FAIL: spans overlap within a track`, and it is
NOT this round's: the same count appears in three builds whose sources span the whole round — the pre-round
package `8Cetra-78ab27d` (2026-10-13 19:24), the round-start package `8Cetra-83b7f5b` (20:16) and HEAD —
while `git log 83b7f5b..HEAD -- core/src/codec/akao core/src/play/player.cpp core/src/play/timeline_expand.cpp
ui/mml_view.cpp` is EMPTY, i.e. no file on that path was touched. Everything else in `tools/verify_checks.ps1`
is green (selftest-ui, selftest-transport, selftest-edit, mml-click, and `--ui-strings` 64 of 64 in en AND ja),
and `ctest` is 69/69 with every gate. The defect is left recorded rather than fixed here because it is the MML
view's span tiling on an FF7 song — outside this round's scope — but it is a real red check and the next round
should not have to bisect it again.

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

## 10. Round 3: the sign that was inverted in all three drivers, and the clock that was frozen

**THE SAME ONE-LINE DEFECT EXISTED IN THREE DRIVERS, and the incremental versions are what settled it.** A
looped tone's pitch is `register / loop duration`, so a loop body that came out LONGER than the ideal plays
FLAT; `loopErrorCents = 1200*log2(ideal/actual)` is therefore ALREADY the sounding error (negative when the
loop is long) and the correction that cancels it is its NEGATIVE. FF4's builder has always carried
`-round(loopLengthErrorCents)`; FF5 was fixed in `3438c9a` and FF6 in `edbcf8a`, and both had been ADDING it,
which doubles the error instead of cancelling it.

| driver | mean `fineTuneCents` before | after | measured by |
|---|---|---|---|
| FF5 whole library | +2.70 | **-2.70** | the Lead's `lead_census tune ff5 -` |
| FF6 song 0 | +1.0 | **-0.99** | the Lead's `lead_census tune ff6 0` |

FF6's fix came out of the user's "all their samples are misaligned" report, and the DISTRIBUTION is what
found it: `unityKey` is 72 on all 71 rows (so not a constant offset), the correction is 0 on 31 rows and
non-zero on 40 (so not uniform), and **all 40 non-zero corrections are on LOOPED rows while 0 of the 31
one-shot rows has one** — so the bank's only per-row pitch quantity was the loop correction and its sign was
backwards. Residual falls from up to ~57 cents (2 x 28) to at most ~1 cent of rounding. The bound worth
keeping: this can only affect looped rows, because a one-shot plays at its natural rate and cannot carry a
bank tuning error.

**TEMPO: THE LAWS ARE EXACT AND WHAT WAS WRONG WAS THE CLOCK.** Both laws were checked against VGMTrans, which
is in this tree at `scratch/ff6/vgmtrans_src/`:
`BPM = period * 60*4233600/(48*65536*17361) = period * 0.00465120` for the target (`AkaoSeq.cpp:207`) and
`BPM = 60000000/(48*(125*TIMER))*operand/256` with `TIMER = 0x24` for V1/V3 and `0x27` for V4
(`AkaoSnesSeq.cpp:547`). They are exact inverses — operand 130 -> 141.059 BPM -> period 30327 -> 141.059 — so
the user's "tempos are off" was never a scale error.
* FF5: `build.tick` (the OUTPUT position, advanced by note durations) diverged from the decoder's ABSOLUTE
  source tick, and FF5 writes its opening commands BEFORE the first note. Instrumented on `111 Tenderness in
  the Air`: nine source tempo commands at ticks 0/48/96/144/1680/1728/1776/1824/1872 and `walktick_before = 0`
  for ALL NINE, so the "a tick-0 tempo is the head tempo" guard dropped eight. The fix is one line — a
  command's own tick is a FLOOR on the output position, applied as a MAX — and it took emitted tempo events
  **211 -> 240** with **17 songs short -> 0**. The Lead verified the count with a different instrument
  (`lead_census`/`opcode_census ff5`: 211 before, 240 after over the same 67 songs).
* The same frozen clock collapsed EVERY header command — octave, program change, volume, pan, ADSR, transpose
  — into output tick 0, so a track's whole opening state arrived at once instead of over its first beat. That
  is a candidate for the user's "the music sequence is out of order" and for the fades and volume shaping
  reading wrong; it is recorded as a candidate, not asserted as the cause.
* FF6: the constant was right but the converter wrote **one tempo per song** — 390 source `$F0` sites, 77
  emitted, **312 mid-song changes dropped** — so a song that changes tempo played every section at its final
  tempo (and the header carried the LAST operand rather than the opening one). Fixed in `edbcf8a`'s follow-up:
  **77 -> 407 emitted `0xE8` events**, the head tempo written only when the source has no tick-0 `$F0`, and the
  head operand now the one the song OPENS with. Gated (`emitted >= source`, plus a floor on the sites).
  The belief that blocked it — "AKAO holds ONE tempo per song" — was refuted by FF5 emitting 211 `0xE8`
  over 67 songs and FF4 135 over 66, i.e. by the other two drivers in this same tree.

**THE EXPORT PATH WAS SUSPECTED FOR "THE WRONG SAMPLES PLAY" AND IS CLEARED.** The user reports samples listed
correctly in the track list but the wrong ones sounding. The Lead measured: (a) the bank's `programMap` agrees
with the track list's library row on **13 of 13** mapped programs of FF6 song 0 (`lead_census ff6map 0`), and
(b) a FRESH export (`--rom FF6SNES/... --snes-song 0 --replace-bank --export-psf`, log shows `bank REPLACED`)
whose `psfinfo --voice-trace` shows program 32 at `art 32 / spuStart 0x364F0`. That looked like the FF7 driver
resolving `program % articulationCount` — it is not: the splice shifts every articulation address by
`bank.spuStart - 0x2000 + 0x1010 + 0x10`, i.e. `0x374D0 - 0xFE0 = 0x364F0`, exactly what our program-32
articulation (art 34, `spuStart 226512`) becomes. Our articulation 0 (`0x2000`) lands at `0x1020` the same way.
**So the exported file carries and plays OUR records**, and the wrong-samples question is left where it
belongs: the app's own resolution/upload path, and whether the per-song SLOT MAP's library row is the sample
the cartridge actually loads — the map and the naming agreeing with each other is not evidence that the map is
right.

**An LFO FIGURE WAS CORRECTED, and the correction matters more than the number.** FF6's converter ledger read
`worstLfoErrorCents = 3072.34`, then `672.34` in an intermediate tree state, and reads **7374.41** in the
committed tree; the 672.34 was quoted before it could be reproduced and is withdrawn. The reason the ledger is
large at all is R-1: the corrected coupled law's clamps fire on **299 of 300** sites, because the corpus's
common (rate 47, depth 18) computes to a ~49 Hz LFO that no FF7 grid can express. So the ledger's size is a
symptom of the open 49 Hz question, NOT of the operand-role fix — which stands independently on the 292-of-300
mask evidence (operand 3 values that a 6-bit field cannot hold, while operand 2 stays in 0..24).

## 11. The FF5 EXPORT is not walkable for 25 of 67 songs — found by the check that did not exist

**THE ORACLE REFUSES A THIRD OF FF5's EXPORTS.** `psfinfo --disasm` on a PSF exported through the shipped
`--rom ... --replace-bank --export-psf` path fails for **25 of the 67 ROM songs** with

    error: UnknownOpcode: track 1: opcode 0xFF has no established meaning (VGMTrans maps it to EVENT_UNIMPLEMENTED)
    (at +0x1C0010)

Songs 12, 13, 15, 17, 18, 19, 21, 23, 27, 29, 30, 33, 34, 35, 37, 39, 40, 41, 43, 45, 46, 47, 49, 50, 55 —
failing tracks 1/2/3/5/7/8, and 24 of the 25 report the SAME coordinate (song 17 differs: `+0x1C0006`, opcode
`0xFC`). The Lead reproduced it independently on song 19 from three exports, in all three `--disasm` variants
(no cap, cap 400) and under `--voice-trace`, while the same file's song disassembles fine one song over.

**WHY THE SUITE WAS GREEN: THE GATE THAT DID NOT EXIST.** `tests/ff5_opcode_widths.cpp` checks each emitted
command's OPERAND COUNT against `opcodeInfo` — a property of the MODEL — so a layout whose operand runs and
terminators do not close is invisible to it. The new gate `tests/ff5_walkable_export.cpp` (registered as test
70, `WORKING_DIRECTORY` set because it opens the ROM by a relative path) converts all 67 songs, encodes each
with the export's own encoder, and walks the bytes from the model's layout: **2 checks, 0 failures, 0 songs
unwalkable.** That PASS is the finding, not a closure: the encoder's bytes walk and the FILE's bytes do not, so
the disagreement lives in the export path — the sequence's placement in the image, or the pointer table's base
— and not in the model, the converter or the encoder.

**A FALSE LEAD, WITHDRAWN BY ITS OWN AUTHOR, and the reason it is recorded:** a cap-dependent difference in
`--disasm` was claimed and then withdrawn after a per-file measurement showed all three variants fail on the
failing file and all three pass on a working one — a number quoted without the file it came from. The census
script's own first version reported "67 walkable, 0 failed" because it launched the app from a subprocess with
no Qt on PATH, so every export wrote NO FILE and a missing file was counted as walkable; that is the docs/44
5A.4 trap, and it is corrected in the script before its numbers are used. Both are in docs/44 11.3.

**THE LEAD HANDED TO THE NEXT SESSION, pinned by the author:** in `akao_seq.cpp:328` the failing message's
`cur` is an index into the sequence the decoder was handed, while the printed `+0x...` is the IMAGE OFFSET of
that sequence — so the two files differ not at that address but in the SEQUENCE BASE and in how many bytes
precede the `FD` prologue (long songs carry more track-pointer bytes before it: Dragon's prologue sits at
sequence +0x0E with pointers `0x02E4`/`0x0304`, Victory's at +0x12 with `0x009E`/`0x00DD`). The next
measurement is a byte diff of the two files' sequence regions from their common `AKAO` start, plus a table walk
of Dragon's track 1 from its absolute offsets (`0x000E, 0x006A, 0x02E4, ...`, verified internally consistent —
track 1 at +0x0E holds `FD 30 04 FE 01 00`, matching `psfinfo`'s own `TimeSignature/Measure` opening).

**AND ONE MORE CLOSED EARLIER IN THE SAME INVESTIGATION**, because it would otherwise be re-tried: the
"171 bytes in front of the lowest track pointer are the missing intro" hypothesis is RETRACTED — those bytes are
not a command stream, and the lowest pointer lands 4-16 bytes into the first command because FF5's track
header is `$E4`/`$D2`/`$D4`/`$F3` followed by one note byte whose index is ORed into the note, so the walk
already starts at the track's first note.

### 11.1 RESOLVED: a stray `$F1` was emitted as a stray `0xC9`, and the stream could not be read

The cause was neither a layout nor a pointer problem — both of those readings were proposed and WITHDRAWN, and
the arithmetic that settles them is in this section's text above. It was a **converter emission** defect of the
same class as the `0xA4`/`0xBC` width bug: every existing gate was green while the converter wrote a stream no
reader could walk.

* The `$F1 LoopEnd` handler fell back to `passes = 1` when its own loop stack was empty and emitted `0xC9 1`
  anyway. MEASURED: **1,089 `0xC9`/`0xCA` closes with no open `0xC8`** across the 67 conversions, each leaving
  the reader's loop state inconsistent and taking a back-edge it should never have taken, which is why the PC
  always ended at sequence byte `0x10` (the header's `0xFF` track-bits byte) and why every refusal named the
  same address.
* The symmetric leak existed too: a `$F0` whose `$F1` the walk never reached left a `0xC8` open — **5** across
  the corpus — and every open still held at a track's end is now closed with `0xCA LoopAgain`, which is what an
  FF5 `$F0` with no `$F1` means.

BEFORE/AFTER, on four instruments including the Lead's own, and the file the user plays:

| instrument | before | after |
|---|---|---|
| `tests/ff5_walkable_export.cpp`, `akao::decodeAt` on the ENCODER's bytes | **31 of 67 REFUSED** | **0 of 67** |
| `probe_file_decode.cpp`, the decoder on the 67 EXPORTED FILES | 31 refused | 0 |
| `walkable_all.ps1`, `psfinfo --disasm` on the 67 exported files | 25 failed | **0** |
| the Lead's `scratch/lead/ff5_pushwalk` (independent, written from the decoder's contract) | 31 (per the above) | **67 converted, 0 REFUSED** |
| stray closes with no open `0xC8` / `0xC8` left unclosed | 1,089 / 5 | **0 / 0** |
| the Lead's opcode census, emitted loop opcodes | `C8 498 / C9 1611 / CA 294` | `C8 837 / C9 482 / CA 339` |
| an exported song that used to refuse (song 19, `psfinfo --disasm`) | `UnknownOpcode ... (at +0x1C0010)` | prints its header and sequence |

The gate is anchored on the DECODER, not on a hand-rolled walk: the linear walk stays as the encoder half and
`akao::decodeAt` is the real check, with the loop-nesting counts printed every run — because the linear walk
cannot see a misresolved jump and therefore passed while the oracle refused 25 files. Without this change the
decoder count returns to **31 of 67**, the stray closes to **1,089** and the leaked opens to **5**.

## 12. The FF5 "missing notes" report, measured: not the tie path, not early stops

The user named *"Ahead on our Way"* for missing strings notes and a bend arriving like a legato. Two mechanisms
could remove material from a decode, and the Lead's own probes refuse both for that song.

**1. The tie path is not the leak.** FF5 has no slur opcode — legato IS the tie note class (`$B4`-`$C2`), which
suppresses the voice's key-off — and the converter classifies each note as Note / Tie / Rest, where a tie is
usable only when something is already sounding. `scratch/lead/ff5_tie_census` over all 67 songs:
**notes 136,352 · ties 2,991 · DANGLING 52 · rests 9,534** — and **0 dangling for song 0 "Ahead on our Way"**
(496 notes, 32 ties, 221 rests), 0 for Tenderness, Victory and The Battle. A dangling hold is emitted as a rest,
so this is the path where notes could vanish silently; it is 0.04% of the corpus and 0% of the named songs.

**2. Early stops are not the leak for that song either.** `scratch/lead/ff5_track_stops` over all 67 songs:
**535 tracks — reachedEnd 105, loopsForever 376, budgetExhausted 0, empty 1, `stoppedOnUnresolvedJump` 54.**
For the named songs: "Ahead on our Way" **unresolved 0, truncated 0**; Victory **0/0**; The Battle **0/0**;
Tenderness **2 unresolved, both truncated**. (The 54 is also the current honest number where docs/44 10.0 still
carries an older snapshot's 96.)

**WHAT THAT LEAVES**, and it is where the FF6 side's remaining item also points: the notes are decoded AND
emitted, so what is missing is what SOUNDS — the articulation/program a track's notes resolve to in the bank, or
the envelope/volume applied. Two shapes fit the user's sentence and both are checkable without the cartridge:
a program whose sample the import did not bring in (a silent note is a fix, not a mystery), or a hold class
applied to a line that actually retriggers at a new pitch (our FF7 tie would then extend one note for ever,
which a listener describes as missing notes plus a late bend). The discriminator is the cartridge's own
per-voice pitch and key-on series against our note events for the same track — the note-level truth test, not
another static analysis.

**AND ONE STRUCTURAL FACT WORTH KEEPING**, because it prevents a fourth attempt at the same thing: `aramBase`
in `kFf5RomSongs` is where the song's **BRR SAMPLE data** sits, not its command stream. Measured on
`111 Tenderness in the Air.spc` at `aramBase` 0x1B80: `1C 6E 6A 71 BA C0 0C C3 9D AA 96 C0 ...`, which as
8 LE u16 gives `6E1C 716A C0BA ...` — values far outside any song block — and whose shapes are BRR blocks. So
the "171 bytes in front of the lowest track pointer are not a command stream" retraction above is right for the
reason that they are SAMPLES, the song's tracks live above that region, and the lowest track pointer is already
inside song data. The same measurement reframes the missing-intro question: the minimum address a track reaches
in a cartridge capture is its LOOP POINT (the driver can only go lower by a backward jump), the snapshot's
`dp $0C` is a position inside the loop body, and the intro is the material between the track's TRUE start and
that loop point — which the decode never walks because it begins mid-body. The true start is what a capture of
a song START (a re-triggering jingle) can supply; that measurement is in flight, and until it lands the intro
question has three refuted hypotheses (a chained table entry, a data-level skip, and a byte-region scan) and
one that is measured-but-undecidable (the mid-play capture, whose circular test is withdrawn in docs/44 11.5).

## 13. THE TWO CONVERTERS DISAGREE ABOUT THE SAME COMMANDS — a source-opcode census, and two real gaps

The user's request is that every opcode be evaluated *against the reference drivers*, and the sharpest
instrument for that turned out to be the two drivers' own disagreement: a command that one converter maps and
the other drops is either a defect in the dropping side or a reason that needs to be measured rather than
asserted. Lead probes `scratch/lead/ff5_source_census` and `ff6_source_census` count each source opcode through
the production decode path over all 67 FF5 and all 77 FF6 songs.

| command | FF5 sites / songs | FF6 sites / songs | FF5 -> FF7 | FF6 -> FF7 |
|---|---|---|---|---|
| TempoFade | `$F4` **2 / 1** | `$F1` **12 / 8** | `0xE9 TempoFade` | **DROPPED** ("the tempo is a ramp and this model carries one tempo") |
| MasterVolume / global volume | `$F8` **0 / 0** | `$F4` **38 / 38** | `0xA3 Volume` | **DROPPED** ("FF7's master volume is not a sequence command") |
| Tuning | `$E9` **10 / 3** | `$DB` 3 / 3 | **DROPPED** ("FF7's `0xD8` is a different scale") | `0xD8 Tuning`, law measured at **0.293 cents/unit** |
| VolumeFade / PanFade | `$D3` 97 / `$D5` 96 | `$C5` 570 / `$C7` 225 | `0xA9` / `0xAB` | `0xA9` / `0xAB` |
| **ADSR (explicit register fields)** | `$EB`-`$EE` 6534 / all songs | `$DD` 304, `$DF` 4, `$E0` 431 / **36 songs** | `0xAD` / `0xB0` + sustain-rate, via docs/46 | **DROPPED** (all as one class) |
| ADSR default (runtime table) | `$EF` 0 | `$E1` **0 sites** | synthesised pair, not `0xB3` | dropped — and the corpus never uses it |

**AND THE LARGEST GAP THE TABLE FOUND, because it is a user-facing one:** FF6's `$DD AdsrAR` / `$DE AdsrDR` /
`$DF AdsrSR` / `$E0 AdsrSL` carry the **same SNES ADSR1/ADSR2 register fields** that FF5's `$EB`-`$EE` convert to
FF7's per-voice ADSR commands through the docs/46 tables — measured `304 / 0 / 4 / 431` sites, i.e. **739
explicit envelope changes across 36 of the 77 songs, discarded as one class** with the reason that "the
per-program table is runtime-built". That reason is true of `$E1 AdsrDefault` alone, **which the corpus never
uses**, and it hid a real conversion. This supersedes the ADSR closure recorded elsewhere: the bank's record
genuinely has no envelope field and the runtime `$1A80` table is genuinely unstable, but the SEQUENCE carries
its own envelope changes and those are the ones the user hears.

**TWO GAPS THE TABLE EXPOSES, both in the FF6 converter and both queued as fixes:**
1. **`$F1 TempoFade` is dropped for a reason the sibling driver refutes.** FF5's `$F4 TempoFade` is emitted as
   FF7's `0xE9 TempoFade` — the target opcode exists and we already emit it — so "this model carries one tempo"
   is not a reason to lose **12 sites in 8 songs**. The operand law has to come from the driver (docs/49 records
   `$F1` at `$11B8` writing `dp $49` length and `dp $8C` new tempo with `dp $46` current, i.e. a three-variable
   model), which is why it is a measurement rather than a copy.
2. **`$F4 MasterVolume` is dropped as "not a sequence command" while FF5's global volume becomes `0xA3 Volume`**,
   which is a sequence command — **38 sites, one in every one of the 38 songs**.
**AND ONE APPARENT GAP THAT IS AN EVALUATED COMPROMISE, recorded so it is not re-opened:** FF5's per-track
`$E2`/`$E3` echo routing (208 + 115 sites) is dropped in favour of ONE global `0xC2` at tick 0
(`akao_snes_v3_convert.cpp:1168`), and FF6's converter does the same class of thing for its per-voice echo with
an explicit "echo routing DISAGREES between tracks: FF7's `0xC2`/`0xC3` are global, so one switch" tally. Both
approximate one global EON mask by design.
**AND ONE FF5 GAP:** `$E9 tuning` — 10 sites in 3 songs — is dropped as "a different scale" while FF6's tuning
is converted through a measured law. docs/44 line 604 already records what is needed to settle it ("`FB40` is
the `$E9` addend", with the pitch law in section 6), so the task is a derivation, not a hunt: express one unit
of the addend in cents through the pitch law and compare it to FF7 `0xD8`'s measured units.

**WHY THIS INSTRUMENT IS WORTH KEEPING:** five of the six findings above are invisible to any single-driver
gate — each converter is internally consistent, its tallies name a reason, and the reason reads plausibly until
the sibling driver is put beside it. The user's own instruction ("look at what we have for the FF4 and FF7
drivers to help — many opcodes may be similar as they are incremental versions") is what turns a tally into a
test.

**AND THE COMPLETENESS HALF OF THE SAME REQUEST, measured rather than asserted.** "Evaluate ALL opcodes" has a
weaker form that is cheap to check and was never checked: *is any opcode that the corpus USES left unhandled?*
Enumerating every source opcode from `0xD2`-`0xFF` (FF5) and `0xC0`-`0xFF` (FF6) through the production decode
path, taking those with `sites > 0`, and looking for a `case 0xNN` in the corresponding converter returns **no
opcode without a case, in either driver**. So nothing is silently ignored: every command either converts, or
drops with a tally that names a reason, and the work this round has been about the QUALITY of those
decisions — five of which the asymmetry test above proved wrong. The audit is one command and worth re-running
after any new command is added to either driver.
