# 42 — The instrument-mapping modal: what a rewrite destroyed, and how to finish the rebuild
> **HISTORICAL (verified 2026-10-25): the rebuild is COMPLETE and its "still open" notes were closed - output audition is docs/80, and the packaged binary was rebuilt for v0.8.0. Do not read them as outstanding work.**


**Status: COMPLETE (2026-10-11).** Stage 1, the transpose column, is `b430cd1`. Stage 2, the two audition
columns, landed in `9932216` and both buttons now render audible PCM — verified with
`AKSEQ_MAP_PREVIEW_DEMO=1`: `input row 1 peak=6150 bank=ff4 arts=22 art=0 name='strings'` and
`output row 1 peak=3778 bank=target arts=99 art=1`. The output column auditions the PROJECT's own FF7 bank
(`fcc44ec`) rather than the app-wide bank, which was the "playing NES sounds" report. What follows is the
record of the decisions that were taken, not outstanding work. The one thing still open is repackaging
`dist\8Cetra\8Cetra.exe`: the link cannot replace a running `akseq-qt.exe`, so it needs the window closed.

## What happened

`ui/io_dialogs.cpp` was rewritten by an unattended run at 13:00 on 2026-10-11: 2235 lines became 782. The
Open modal lost its overhaul (frameless window, ✕ header, the FC/NES · SFC/SNES · PSX platform labels, the
chevrons, and the press/release click fix) — **all of that is repaired** and committed in `c10af28` /
`b430cd1`.

`InstrumentMappingDialog` lost its *function*, not just its chrome. The rewrite left this note in the file:

> *"these five bodies were in this file's reverted content. They are BASE-CLASS PASS-THROUGHS on purpose…
> the drag-to-move, centring and preview-stop niceties have to be re-applied by their author."*

**There is no copy to restore from.** `git show HEAD:ui/io_dialogs.cpp` at the time of the rewrite was 676
lines and contained **zero** occurrences of `SquarePlayButton`, `StepArrowButton` or `kMaxTranspose`; the
full version only ever existed in the working tree, which the rewrite overwrote. Verified by grep across the
whole workspace: those identifiers survive only in `docs/archive/17-qt-migration-plan.md` prose.

## Stage 1 — DONE (`b430cd1`)

The **transpose column**, restored against the contract the header still declared (`transpose_`, `stepUp_`,
`stepDown_`, `transposeFor()`, and `InstrumentMappingResult::transpose`):

- the row area is a **measured QGridLayout**, not a `QFormLayout`: a transpose has to sit *between* the
  input and the output, because that is the order the decision is made in. Columns are
  `[name] [input] [transpose] [output] [output-play] [slack]`.
- per row: a `NoButtons` value box (`-48..+48`, committed on focus-out) with **our own two arrows stacked**
  at its right — Qt's stepper is two arrows side by side, which doubles the column for a one-semitone step.
- every dropdown is as wide as the widest entry in the whole column (measured from the font, including the
  `" - closest match"` suffix this dialog appends), so no row elides and the steppers line up.
- the accept pass reads the **mapping and the transpose in one pass**, so the two cannot disagree.

Also fixed while there (both were silent lies): `map.noModel` was unreachable because the rewrite stopped
setting `modelSize_`, so a modal handed no model blamed every instrument's *name*; and
`map.transpose.hint` promised *"-24 to +24"* while the box allowed 48 — the sentence now takes `{range}`
from `kMaxTranspose` in both catalogs.

## Stage 2 — NOT STARTED: the two audition columns

What the header still promises and nothing implements:

| member | contract |
| --- | --- |
| `ImportPreviewEngine` (fwd-declared, `preview_`) | the modal's own preview engine, defined in `io_dialogs.cpp` |
| `startPreview(int snesId, bool output, QToolButton*)` | press a row's preview; `output` picks the column |
| `stopPreview()` | **ONE slot, deliberately** — a queue would play the previous instrument first |
| `setPreviewButton(QToolButton*, bool playing)` | the button showing STOP |
| `previewCount_`, `previewPeak_`, `lastSlotChecksum_` | "a press reached the engine", "the slot was not silent", and **which bank** produced it |
| `printOutputRenderProof()`, `runPreviewDemo()`, `runCancelCheck()` | the gated `AKSEQ_MAP_*` hooks |
| `layoutReportForCheck()` | asserts the layout numbers a screenshot is otherwise used for |

### The decision that blocks it

**There is no reusable audio device.** `AudioOutput` is only *forward-declared* in `ui/playback.h`
(`class AudioOutput;`, line 35) and defined inside `playback.cpp`, so the modal cannot reach it. The dialog
is handed no `Playback` either — its constructor takes theme, the two name/patch maps, the model and the
banks only. So the original engine did one of:

1. **owned its own output** — a second device stream, opened only while a preview plays. Self-contained, but
   two streams in one process needs care on the shared-mode device this project uses, and it duplicates
   device code; **or**
2. **borrowed the shell's** — which means changing the constructor to take `Playback*` (or exposing a small
   `audition` interface from it), touching `shell.cpp`'s call site in `openSnesSong` and every check that
   builds this modal (`MainWindow::dialogForCheck("map")`).

**Recommended: (2), narrowed.** Add one method to `Playback` — `playPreviewSlot(const AkaoBank&,
int articulation, int key, int semitones)` plus `stopPreviewSlot()` and a peak/checksum read — and pass the
shell's `Playback` into the dialog. It reuses the device, the ring buffer and the resampler that already
work, keeps ONE audio owner per process, and makes the preview audible *with the song playing*, which is the
case that matters when auditioning a mapping. `ImportPreviewEngine` then becomes a thin owner of "which slot
is playing", not a device owner.

### The rendering contract to keep

- **Input** renders the SOURCE bank (`banks_.ff4Bank`) at the pitch the INPUT driver plays it, and **ignores
  the transpose** — the source is not retuned.
- **Output** renders through `targetBank_` (the project's own driver bank, resolved in the constructor —
  never the source) and **applies** the row's transpose.
- `lastOutputProgram_` / `lastOutputKey_` are recorded on an output press so the proof can render the same
  program and key through both banks and compare **checksums**, not peaks: a peak cannot tell two banks
  apart, a checksum can.
- Empty banks fall back to the Player's synthetic preview bank, so a button still starts sound rather than
  being a dead control (see the note on `ImportPreviewBanks` in `ui/io_dialogs.h`).

### Buttons

`SquarePlayButton` was a local painted class: a square button showing PLAY or STOP, sized so the input and
output buttons in a row are identical. `StepArrowButton` (restored in stage 1) is the cheaper sibling — it
uses a glyph and a flat stylesheet rule rather than a paint routine, and it is worth deciding whether
`SquarePlayButton` should follow the same route (glyph + `#mapPlayButton` rule) instead of a second custom
paint class.

## Verification when stage 2 lands

- `ninja -C build-ui` — **full** build, not just `akseq-qt`: `loc_catalog` links the generated header, and a
  catalog change with only `akseq-qt` rebuilt left a stale test binary that failed 5 checks (seen this
  round). Then `ctest` 55/55.
- `tools/verify_checks.ps1` — every check exit 0 with no FAIL except the pre-existing `mml-spans` overlaps.
- `AKSEQ_MAP_PREVIEW_DEMO=1` and `AKSEQ_MAP_CANCEL_CHECK=1` runs: the count proves a press reached the
  engine, the peak proves the slot was not silent, the checksum proves *which bank* answered, and the cancel
  check proves a rejected modal hands back nothing (that last one is already restored in `done()`).
- Screenshots via `--rom "FF4SNES/Final Fantasy IV (Japan).sfc" --snes-song 10 --shot-dialog map`, and the
  same with `--locale ja`. Note `--shot-dialog` needs `--shot-dialog-dir` with an **existing** directory, or
  it writes into the working copy root.


## Round notes (2026-10-11, later) - two items left open

**The output preview plays the wrong driver's samples.** `shell.cpp` passes
`preview.ff7Bank = playback_.sharedBank()` at both call sites (5689-5691 and 6536-6537): the bank loaded
APP-WIDE. After an NES import that is the NES bank, so the mapping modal's "output driver" auditions NES
sound. The user's own framing is the requirement: *"each driver needs to lock in its own sample set by
default whenever a song is opening and utilize those instead of using what sample sets are in the app at
the time."* The fix is to resolve the FF7 bank for the PROJECT (the bank the import will actually play
through) rather than reading the live playback bank - which is also what the header comment on `targetBank_`
always said ("resolved in the constructor from the PROJECT's own image, never from the source bank"). The
factory to build it was not identified before this round ended.

**The play buttons still render silence.** The gated check reports
`map preview input row 1: pressed=1 peak=0 bank=present` (and the same for output): the press reaches the
engine and a bank is present, but nothing is rendered. Working hypothesis, to verify first: the INPUT button
previews `program = snesId` (row 1 -> 1), while the FF4 bank built for import stores its samples under the
slot-encoded programs (`0x40 + k`, see the import log's "0x40 sample 7 flute -> program 46"), so program 1
resolves to no sample. Prefer the bank's ACTUAL articulation for the row (the caller holds the
sample-to-program map as `snesEntry.sampleIds`) over assuming the SNES program id is an articulation index.
`AKSEQ_MAP_PREVIEW_DEMO=1` is the check; the item is done when it prints `peak>0` for both columns.

**A layout regression outside this modal, not investigated.** The user reports the arrangement's W (write
badge, `arrangement.write.badge`) and S (`mml.state.solo`) controls "flipped around" in the main sequence
layout. Nothing in these rounds touched the arrangement view; the likely source is one of the parallel
writers' rounds. Start from `git log -p` on `ui/arrangement_view.cpp` and `ui/song_panel.cpp`.
