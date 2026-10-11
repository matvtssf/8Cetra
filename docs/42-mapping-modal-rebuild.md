# 42 — The instrument-mapping modal: what a rewrite destroyed, and how to finish the rebuild

**Status: half rebuilt. Stage 1 is committed and pushed (`b430cd1`); stage 2 is specified below and NOT
started.** This file exists so the second half starts from a decision rather than from another dig.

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
whole workspace: those identifiers survive only in `docs/17-qt-migration-plan.md` prose.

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
