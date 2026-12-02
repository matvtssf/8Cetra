# 219 — A hub-first song converted to Impulse Tracker: the tempo, and whose instrument names

The owner, 2026-11-21:

> I just tried converting a twilight princess song to impulse tracker and all the instrument names are using
> FF7 instruments?? I thought we stopped making FF7 Akao the basis of the hub format? I also thought we fixed
> cross platform conversions? The tempo for the music is slower etc too

Three separate faults, all three measured on the shipped binary before anything was changed. The instrument
names and the tempo are different bugs that happen to look like one report; neither was in the Impulse Tracker
writer.

Reproducing command (both defects come from it):

```
8Cetra.exe --gc-set "gc\twilight\Legend of Zelda, The - Twilight Princess (USA).rvz" --gc-song 139 \
            --output-driver it --export-psf shop04.it
```

`shop04.bms` is GameCube song **139** of 295. The hub says `ticks_per_quarter: 120`, `length_ticks: 12478`,
`tempo_map: [{tick 0, 128 BPM}]` — 48.74 s — and the transport agrees.

## 219.1 The tempo: 121.93 BPM where the song is 128

**Measured (pre-fix).** The module came out `orders=66 instruments=4 samples=4 patterns=65`, header
`speed=1 tempo=203`, 770,407 bytes. An Impulse Tracker tick lasts `2.5/tempo` seconds and 24 ticks are a beat,
so `tempo 203` is **121.93 BPM**: the exported song ran **5.1 % slow** for its whole length.

**Cause, and it is not the writer.** A GameCube/Wii document's canonical model is built at the **source's** tick
base — `gc_import.cpp` sets `result.sequence.ppqn = score.timing.ticksPerQuarter`, i.e. the hub's 120 — and it
states its tempo the AKAO way, with a 16-bit `0xE8` period:

```
period = 65536 * ppq * (0x43D1 / (33868800/8)) * bpm / 60
```

At 48 ppq (the AKAO driver's own base, `codec::akao::kPpqn`) that field tops out at 304.82 BPM, which is the
figure `docs/49` records for period 65535. At **120 ppq it tops out at 121.93 BPM**, and `shop04` is 128. The
import clamped the period to 65535 **silently**, and every reader of that event — the Song Info tempo KPI, the
PS1 fallback Player, and the `.it` writer — was told 121.93 BPM. The hub was right the whole time; nothing said
the model disagreed with it.

**Fix 1 — the export gets the hub's own realization.** `exportPsfWithOutputDriver` has handed its writers a
`hub::realizePsxSequence` projection for a while (docs/207 §207.1 is the round that put the tick-base rescale
there). `exportItModule` did not: it went straight from the display model, so the one writer that reads tempo off
the model kept the clamped value. It now realizes the session hub for the `it` target under one condition — the
document's tick base is **not** `codec::akao::kPpqn` — so an FF7/FF8/FF9/SNES or imported-module document (already
at 48) keeps the old byte-for-byte route, and only a model whose own tempo cannot be trusted is re-projected. The
export detail names what happened, including the realization's own report:

```
export: the writer was handed the session HUB0 realization (876 note(s), 1 tempo point(s), 48 ticks per quarter)
        instead of the 120-ppqn document model, whose 16-bit AKAO tempo period cannot state this song's tempo
export: psx realize: the hub's 120 ticks per quarter were rescaled to 48 (the AKAO driver's own beat) over 12 track(s)
```

**Fix 2 — the clamp is counted, not silent** (`gc_import.cpp`, docs/217 §217.8's rule). A tempo point whose
period would exceed 65535 now reports:

```
1 tempo point(s) exceed what a 16-bit AKAO period can state at 120 ticks per quarter (the ceiling is 121.93 BPM
there): the canonical model says 121.93 BPM where the hub says 128.00 BPM. Playback reads the hub and is
unaffected; a writer that reads the model's 0xE8 (the Impulse Tracker export) would be slow by that ratio.
```

**Measured after (same command line, same song):** `orders=41 instruments=5 samples=4 patterns=40`, header
`speed=1 tempo=128`, 550,233 bytes. Tempo 128 at 1 tick per row is exactly 128 BPM, and the music runs its
48.74 s. The extra instrument and the lower pattern count are the realization's own shape (the level lanes are
now AKAO commands per track, so one more articulation is played and less padding is written).

## 219.2 The instrument names: FF7's 128 programs on a GameCube song

**Measured.** After loading `shop04` and changing the output driver to Impulse Tracker — the order the owner
takes, because the Export dialog's format follows the session driver — the Instruments tab read
**`INSTRUMENTS (128)`** under the heading `GAMECUBE / WII SOURCE BANK`, listing FF7's catalogue verbatim:
`000 Sine Wave Mid`, `001 Bsine`, `002 prophet`, `003 moog`, `004 resonantnoise`, `005 pinknoise`,
`006 cnoise`, `007 gun1`, … This is a **captured screenshot**, not a reading of the code.

**Cause.** `MainWindow::rebuildInstrumentModelFromTargetManifest` answers "which set is this sequence converted
INTO" and rebuilds the session model from the FF7 name seed plus `targetInstrumentManifestPath()`, which returns
the project's FF7 catalogue **for every driver** (the function's own comment says so: "this build produces
exactly one target: FF7"). For `it` that answer is meaningless — the tracker's output carries the module's own
samples, and `resolveTargetLibrary` already refuses `it` by name as the documented exception — but the rebuild
ran anyway, so a GameCube song's four instruments were replaced by FF7's 128 and every surface that reads
`instrumentModel_` called the result the song's instruments.

**Fix.** `targetHasSoundLibrary(targetDriverId)` is now the one home of the exception (it returns false for `it`
and true for every game driver). When the target has no library of its own **and** the loaded document brought
its own instrument list (a GC/Wii hub import, an N64 set, an `.it` module), that list stays the session model and
the FF7 catalogue is not borrowed. A target that does have a library keeps the old behaviour exactly, FF7
included, because the mapping modal's OUTPUT column is a real question there.

**Proven non-vacuous.** The same command with the guard forced off (`targetHasSoundLibrary` → `true`, one line,
rebuilt) produced the `INSTRUMENTS (128)` screenshot above; with the guard in place the same command produced
`INSTRUMENTS (4) · GAMECUBE / WII SOURCE BANK` — `GC bank 11 program 0 / 190 / 7 / 120` — while the status bar
still read `Current Driver System: IMPULSE TRACKER (IT2)`. The check would pass on a build with the defect,
which is why the defect was reproduced first.

**The `.it` file itself never carried FF7 names**, before or after this fix: its instruments are named from the
bank (`GC bank 11 program 0`, …). The wrong names were in the session model — the pane, the track rows and
anything else reading `instrumentModel_`.

## 219.3 The samples (same day, the owner's follow-up: "samples are still wrong when converted to IT")

The tempo and the names were right and the module still did not sound like the song, because **the samples were
not the song's instruments**. Measured on the module the tempo fix produced (4 samples, 5 instruments):

| instrument | what its key map named | notes that reached it |
|---|---|---|
| 1, program 0 | sample 0 for **109 of 120 keys** | 47 |
| 2, program 190 (the lead) | sample 0 for **120 of 120 keys** — silent | 0 |
| 3-5, appended 1:1 | one sample across the whole keyboard | rest |
| the song's drums | a **melodic** slot, transposed by key | 612 of 876 notes |

Four separate causes, all four fixed:

**1. The writer only counted articulations a PROGRAM event names.** `instrumentFromModel` builds each written
instrument's keyboard table from the model's regions/kit records/assigned samples, and none of those are
program events, so those articulations were never written and every map entry they needed was clamped to "no
sample". Fixed in `collectUsedArticulations`: every sample id an exported instrument's key map names is
collected, and an id that is not a bank articulation is *counted and named* rather than joined by accident
(the silent-clamp rule, docs/217 §217.8). New `it_write` check: a two-zone key split whose high zone names an
articulation the sequence never plays must still write that sample and name it in the map.

**2. The GameCube/Wii model does not index the bank at all, so that join cannot be made.**
`config::Sample::id` means "the bank's articulation index" (what `it_bank.cpp` produces for a module), but
`gcSlotInstrumentModelFromHub` numbers its samples by the SOURCE's hub sample list — **684 rows against a
115-articulation baked bank**. The shell therefore no longer hands this writer a hub-keyed model
(`exportItModule` reports why), and the writer builds its instruments 1:1 from the bank's `programMap`, which is
the bake's own (bank, program) → articulation answer. *(CORRECTED 2026-12-01: "1:1 from the programMap" was this
round's state. The writer now builds one IT instrument per **`AkaoBank::instrumentLayout`** grouping where the
bank declares one, from the entry's key regions, and the bake publishes every region rather than the first —
docs/229 §229.2/§229.3; AGENTS.md §16.)*

**3. A percussion track's key selects a bank kit row, and nothing said so.** The bake publishes each kit piece
as its own articulation carrying `percussionIndex`, addressed from a sequence through
`programMap[64 + key]` — a region that reaches only keys 0..63, while TP `shop04`'s kit runs 30..100 and no
event in the sequence emits even the half that fits. Impulse Tracker needs no such convention: the instrument
column addresses any instrument. The writer now resolves a percussion-track note by the bank's own
`percussionIndex`, writes it at the row's **unity pitch** (a kick is a kick whatever key triggered it, the same
law the 0xEC overlay path already used), and reuses the bank route's instrument instead of appending a
duplicate (the first version wrote 30 instruments for 17 sounds — caught by reading the module, not the report).

**4. The PSF route's polyphonic split was refused for the wrong reason, and this writer does not share it.**
docs/207 §207.6 kept `splitPolyphonicTracks` off because `bakeSourceByteEffects` keys its work by hub track
index and refuses a track-count mismatch. The IT writer has no such bake and no ceiling below IT's 64 channels,
so the split is ON for this target. MEASURED on `shop04`: the hub's 876 notes reached the module as **739** with
the split off and the other 137 were dropped as "shared a row/channel after quantisation"; with it on, **876**.

**Measured after** (same command line, same song): `orders=8 instruments=19 samples=17 patterns=7 speed=6
tempo=128` — **876 note cells**, 19 channels all used, every instrument's 120 keys naming a real sample, the 14
percussion instruments each written at unity note 48 (0-based C-5), the 3 melodic lanes carrying their own
pitches, and the music still 48.74 s at 128 BPM.

**Regression:** FF7 `101 The Prelude` -> IT is byte-for-byte unchanged at **159,856 bytes** (that document is
48 ppq, so no realization runs and its model-free route is untouched); an `.it` re-opened and re-exported keeps
its 7 samples and its tempo.

## 219.4 The seam that made it unreproducible

`--output-driver` is applied **before** any song opens, and a load then re-derives its target from the source, so
the pre-load flag never takes the `onDriverChange` path — which is the path that rebuilds the instrument model.
That is why this defect survived a round of export auditing (docs/206) that measured the IT writer directly.

`--driver-change <id>` now runs **after** the load and calls the same `onDriverChange` the Song Info pane's
Change button calls, at 600 ms: after every load flag, before the 900 ms export seams, so
`load → change → export` is one reproducible command line.

## 219.5 Still open (named, not fixed)

* **In-app playback after switching a GC/Wii song to a target that plays the model.** The software-mixer target
  reads the canonical model, not the hub, so it plays 121.93 BPM — the transport shows `121.93` and `51.17 s`
  where the GC target showed `128.00` and `48.74 s`. The export is now right because it takes the hub's tempo;
  the session playback cannot be, short of either giving this target the hub (its sample ids are JAudio wave
  keys, not `psx:smp:`, so the hub cannot drive that mixer) or rescaling the display model to the AKAO base —
  the change docs/207 §207.1 does for the PSX projection only, and a change with a much wider blast radius
  (every tick the editor shows, and `sessionHubDisagreesWithDocument` compares hub ticks with the model's).
  This is the honest remainder of the owner's "the tempo for the music is slower": named here so the next round
  starts from it. *(CORRECTED 2026-12-01, direction only: the divergence is a HUB-CONSUMPTION gap, not a
  permanent remainder. AGENTS.md §16.3 makes "the editor and the export agree" the acceptance test, so the fix
  is the one the bullet calls "giving this target the hub", not living with 121.93; the display model stating a
  fact the hub already states is the defect class §16.2 names.)*
* **The GC hub's loop is `1766..1766` ticks at 48 ppq** (`4416..4416` at 120) — start equals end, so the
  realization reports `NOT realized (named): the hub's loop structure (kind infinite, ticks 1766..1766) has no
  AKAO spelling` and the module carries no `Bxx`. `shop04` loops in game; the projection is taking the wrong
  tick for one end.
* **The bake still bakes 113 kit rows for a song that keys 13.** 98 of the bank's 115 articulations are never
  played, so they are (correctly) not written — but the bake's Perc-table census is the whole bank's, and the
  same limitation the module path already reports applies to the model: only the FIRST key region of a
  multi-region instrument is baked, so a key-split instrument still plays one sample in the module.
  *(CORRECTED 2026-12-01: every key region is baked and published through `AkaoBank::instrumentLayout` now, and
  the module carries the 2- and 3-region key maps — docs/229 §229.3; AGENTS.md §16.)*
* **A song needing more than 64 monophonic lanes** would now be held to IT's channel count by the split's own
  budget; the realization names what it dropped, and this song needed 19.

## 219.6 Verification

| what | how | result |
|---|---|---|
| tempo before | `dump_it.py shop04.it` | `speed=1 tempo=203` → 121.93 BPM |
| tempo after | `dump_it.py shop04-fixed.it` | `speed=1 tempo=128` → 128 BPM |
| names before | `--driver-change it --rail 3 --screenshot` (guard off) | `INSTRUMENTS (128)`, `Sine Wave Mid`… |
| names after | same command, guard on | `INSTRUMENTS (4)`, `GC bank 11 program 0`… |
| samples before | `shop04-kit2.it` decoded | 4 samples; lead instrument 120/120 keys → sample 0 |
| samples after | `shop04-split.it` decoded | 17 samples / 19 instruments; 876 note cells; 14 drums at unity note 48; tempo 128 |
| FF7 regression | `101 The Prelude` → IT | 159,856 bytes, unchanged |
| tests | `ctest -R "it_write|it_import|hub_planner|gate_ui|instrument_standard"` | all passed (2 new sample checks in `it_write`) |
| build | `pwsh -File tools/devbuild.ps1 -Target akseq_core,akseq-qt` | exit 0, zero warnings (`/W4 /WX`) |
| per-push gate | `pwsh -File tools/verify_area.ps1` | 17/17 passed (`gc_codec`/`gc_driver` SKIP: extracted TP `.arc` fixtures not on disk) |

Artefacts: `scratch/tp-it/` (`shop04.it`, `shop04-fixed.it`, `export.log`, `export-fixed.log`,
`instruments-probe.png`, `instruments-fixed.png`, `dump_it.py`).
