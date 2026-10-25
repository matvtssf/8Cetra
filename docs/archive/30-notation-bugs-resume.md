# 30 - Sequencer bugs — round resume (notation row height, loop rendering, seek)
> **HISTORICAL (verified 2026-10-25): all three bugs were fixed and shipped; the "Known remaining defect" (inherited scale) was resolved later (ui/shell.cpp saveViewSettings uses userChoseScale_). This is the round record.**


All three reported bugs are fixed and verified **against `dist\8Cetra\8Cetra.exe`** — the binary the user
launches, not just `build-ui`.

## Bug 1 — "the note previews are so odd" (Honeybee Manor)

**What the user saw:** the timeline plays the pizzicato high-to-low, the notation preview reads low-to-high.

### Ground truth, measured

`psfinfo --disasm` on `FF7PSF\116 Honeybee Manor.minipsf`:

| track | program | first 12 keys | shape |
|---|---|---|---|
| 1 | 27 (pizzicato), then 46 (harp at tick 2496) | 65,66,68,68,66,65,63,66,65,61,60,61 | up then down |
| 5 | 51 (synth strings) | 56,51,49,56,51,49,... | **descending, repeated** |

`psfinfo --voice-trace` confirms the **Player keys on exactly what the model says** (track 3/4 keys
40,41,42,52,53,54 at the model's own ticks). The audio and the model agree, so the fault was on screen.

### Two defects, both fixed

**A. The row height was fitted to every track, not the selected one.**

`ui/piano_roll_view.cpp` accumulated the key range over `seq_->tracks` — all sixteen — while the painter draws
only `selectedTrack_`. Measured `keyLow=19 keyHigh=81 rowHeight=5` for a track spanning keys 49..56: sixty-three
semitones where eight were needed, so notes were drawn at roughly a fifth of their proper size. Eight-pixel
blocks in a 63-row column is what "lower to high" and "so odd" look like read off a screen.

Fixed by giving `PianoRollOptions` a `track` field (`-1` = all, which the SVG export keeps), honouring it in the
core's range loop, and passing `selectedTrack_` from the view.

**B. The layout was cached and never rebuilt on selection.**

`setSelectedTrack` called `invalidateStaticCache()`, which drops the **paint** cache — but the **layout** is a
separate thing, kept alive by `hasLayout_` and keyed on `cacheSelectedTrack_`. Selecting another track changed
what was drawn and left the previous layout's key range in place, so `--track 1`, `--track 3` and `--track 5`
all reported the same `19..81 / 5px`. Fixed by clearing `hasLayout_` and rebuilding in `setSelectedTrack`.

### Verified

```
before: every track -> keyLow=19 keyHigh=81 rowHeight=5
after:  --track 1 -> 55..79 rowHeight=14
        --track 3 -> 39..61 rowHeight=16
        --track 5 -> 48..59 rowHeight=22
```

Track 5's model order `56, 51, 49` draws at y `117, 227, 271` — differences of exactly 5 and 2 rows for gaps of
5 and 2 semitones, high pitch at small y. **The pitch rendering was never inverted**; the reading of an
inverted repeat came from blocks too small to resolve. The core's own mapping is
`yForKey = kMarginTop + (keyHigh - key) * rowHeight`.

`PianoRollView::noteOrderReport()` now reports the drawn order as `(tick, key, y)` with a
CONSISTENT/INVERTED verdict, wired into the geometry report. It applies the **painter's own track filter** —
reading `layout_.notes` unfiltered reported every track at once and made a correct pane look wrong.

## Bug 2 — "the notation doesn't accurately display the notation played" (Shinra Corporation)

**Cause.** The notation drew the **model** timeline, where a counted loop (0xC8/0xC9) appears **once**, while
the playhead, the bar lines and the audio all run on the **music** timeline, where the loop repeats.
`timeline_expand.h` states it directly:

> *"An editor that drew the MODEL timeline therefore put its playhead at a position that no longer matched the
> notes under it as soon as it passed the first counted loop."*

`ui/piano_roll_view.cpp:379-382` already recorded the measurement (9598 against 11520). The **scale** was
synchronised; the **notes** were not.

**Fix.** The shell builds an expanded `Sequence` from `playback_.musicTimeline()` — `ExpandedTrack` is
`{sourceTrack, events}`, the same shape as `Track`, so the unrolled events are presented in the form the
existing layout code already takes, with the model's metadata (ppqn, metre) kept. `refreshExpandedForViews()`
runs immediately after `hasMusicTimeline_ = playback_.hasMusicTimeline()`, and the notation is fed
`expandedSeq_` when available, falling back to the model so a song is never drawn blank.

A truncated track (`ExpandedTrack::truncated`) is recorded as not reaching its end, because a silently
truncated track is a wrong picture rather than a shorter one.

**Verified** — Shinra track 1, whose model holds 14 notes:

```
noteOrder: keyLow=69 keyHigh=86 rowHeight=20 selectedTrack=0 drawn=32
           (t192 k70) (t288 k72) (t384 k73) (t432 k75) (t480 k77) (t528 k79) (t576 k81) (t1728 k70)
```

`drawn=32` is the unrolled count, and the cycle repeats at `t1728` — matching the `#8` badge on the region. The
screenshot shows the arpeggio climbing C5→C6 and repeating on the beat.

## Bug 3 — click jumps then snaps back

**Fixed and verified.** `seekToTick` is a *request* the render thread applies later, so `displayTick()` keeps
reporting the old position; the 16 ms transport poll reads `displayTick()` and writes it into `playheadTick_`,
so the click moved the indicator and the next poll put it back. `playback.h:91` documents this beside
`holdAtTick` — and the progress bar already used `holdAtTick`, which is why the progress bar worked and the
panes did not.

Both seek paths (`MainWindow::seekTo` and the arrangement's `playheadSeeked` handler) now use `holdAtTick`.

```
seekWiring:   handlerInstalled=1 moved=1 landed=5760 expected=5760 -> PASS
timelineSeek: clickedX=926 wantTick=4541 playhead=4541 was=0       -> PASS
seekHold:     target=4896 displayed=4896 barTick=4896              -> PASS
```

`seekHoldSelfTest` reads the position **the way the poll reads it**, which is what catches a snap-back; the
earlier checks read the tick immediately after seeking and passed before the fix.

## Also fixed

- `progress_->setSeekHandler(...)` was **never called**, so `TransportProgress`'s entire click-and-drag scrub
  path was unreachable and `seekHandler_` was always null. Added at `ui/shell.cpp:1403`, with
  `hasSeekHandler()` exposed so "not wired" can never again look identical to "wired".
- `ArrangementView` had **no seek path at all** — no signal, no handler. Added `playheadSeeked`, `tickForX`,
  `seekFromX`, ruler and lane clicking, and drag-to-scrub.
- The notation seeked only from its 22 px ruler; an empty-space click in the note area now seeks too.

## Known remaining defect (not one of the three)

**Songs after the first still inherit the first song's scale.** `saveViewSettings` writes
`wroteFit=0 wrotePpt=1.000000` because `scaleWasChosen()` is true when a remembered scale was restored from the
settings file — so a restored scale is recorded as a user's choice and then applied to the next song instead of
fitting it. The one-line suspect is the `chosenAbsolute` condition in `saveViewSettings`: it should be false
when the scale came from a *restore* rather than a zoom this session.

## Verification state

Zero warnings in `ui/` · `ctest` **46/46** · all five `--selftest-*` exit 0 with 0 FAIL · `--ui-strings`
**45/45** in both `en` and `ja` · no stray processes.

`dist\8Cetra\8Cetra.exe` repackaged **20:57**, no Mark of the Web, and all three fixes verified inside it.

Note: a self-test can FAIL from a **stale settings file** rather than a regression —
`follow: insideStayed=0 ... axisStored=1.000000` reproduced only with an old `akseq-settings.txt` present and
PASSes from a clean one. Delete `akseq-settings.txt` and `%APPDATA%\8Cetra\settings.txt` before reading a
failure as real.

## Measurement tools added

- `PianoRollView::noteOrderReport()` — drawn order as `(tick, key, y)` plus CONSISTENT/INVERTED.
- `MainWindow::seekWiringSelfTest()` — drives the progress bar's own handler, not the signal behind it.
- `MainWindow::timelineSeekSelfTest()` — drives the arrangement's click path.
- `MainWindow::seekHoldSelfTest()` — the poll's own read, the one that catches a snap-back.
- `--song N` — loads the Nth sidebar song mid-run, for song-switch cases.

## Process notes (the user's request, reproduced here)

The user's standing complaint: items were diagnosed and left, and "fixed" was claimed three times for work that
was not in the binary they run. `AGENTS.md` sections 4 and 5 now cover both. The three traps:

1. **Verifying a different binary than the user launches.** `build-ui\ui\akseq-qt.exe` was tested for hours
   while `dist\8Cetra\8Cetra.exe` — 19 hours older — was what ran. Also: `package_dist.ps1` defaults to the
   stale `build-release` tree; pass `-BuildDir build-ui`.
2. **A check that cannot fail.** Zoom persistence was "verified" four times by checks confirming the value was
   saved and read, never that the pane drew at it.
3. **A diagnosis reported as progress.** Bug 2 was diagnosed and left; bug 1 was not opened at all.
