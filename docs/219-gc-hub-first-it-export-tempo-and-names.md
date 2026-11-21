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

## 219.3 The seam that made it unreproducible

`--output-driver` is applied **before** any song opens, and a load then re-derives its target from the source, so
the pre-load flag never takes the `onDriverChange` path — which is the path that rebuilds the instrument model.
That is why this defect survived a round of export auditing (docs/206) that measured the IT writer directly.

`--driver-change <id>` now runs **after** the load and calls the same `onDriverChange` the Song Info pane's
Change button calls, at 600 ms: after every load flag, before the 900 ms export seams, so
`load → change → export` is one reproducible command line.

## 219.4 Still open (named, not fixed)

* **In-app playback after switching a GC/Wii song to a target that plays the model.** The software-mixer target
  reads the canonical model, not the hub, so it plays 121.93 BPM — the transport shows `121.93` and `51.17 s`
  where the GC target showed `128.00` and `48.74 s`. The export is now right because it takes the hub's tempo;
  the session playback cannot be, short of either giving this target the hub (its sample ids are JAudio wave
  keys, not `psx:smp:`, so the hub cannot drive that mixer) or rescaling the display model to the AKAO base —
  the change docs/207 §207.1 does for the PSX projection only, and a change with a much wider blast radius
  (every tick the editor shows, and `sessionHubDisagreesWithDocument` compares hub ticks with the model's).
  This is the honest remainder of the owner's "the tempo for the music is slower": named here so the next round
  starts from it.
* **The GC hub's loop is `1766..1766` ticks at 48 ppq** (`4416..4416` at 120) — start equals end, so the
  realization reports `NOT realized (named): the hub's loop structure (kind infinite, ticks 1766..1766) has no
  AKAO spelling` and the module carries no `Bxx`. `shop04` loops in game; the projection is taking the wrong
  tick for one end.

## 219.5 Verification

| what | how | result |
|---|---|---|
| tempo before | `dump_it.py shop04.it` | `speed=1 tempo=203` → 121.93 BPM |
| tempo after | `dump_it.py shop04-fixed.it` | `speed=1 tempo=128` → 128 BPM |
| names before | `--driver-change it --rail 3 --screenshot` (guard off) | `INSTRUMENTS (128)`, `Sine Wave Mid`… |
| names after | same command, guard on | `INSTRUMENTS (4)`, `GC bank 11 program 0`… |
| build | `pwsh -File tools/devbuild.ps1 -Target akseq_core,akseq-qt` | exit 0, zero warnings (`/W4 /WX`) |
| per-push gate | `pwsh -File tools/verify_area.ps1` | 9/9 passed (`gc_codec`/`gc_driver` SKIP: the extracted TP `.arc` fixtures are not on disk) |
| affected tests | `ctest -R "hub_planner|it_write|it_import|akao_encode|gate_ui|gate_song_info|gate_mcp_transport|instrument_standard|driver_registry|loc_catalog|unit_known_answers"` | all passed |

Artefacts: `scratch/tp-it/` (`shop04.it`, `shop04-fixed.it`, `export.log`, `export-fixed.log`,
`instruments-probe.png`, `instruments-fixed.png`, `dump_it.py`).
