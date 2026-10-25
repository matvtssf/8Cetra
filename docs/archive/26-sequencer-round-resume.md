# 26 — Sequencer tab: what is done, what is left
> **HISTORICAL (verified 2026-10-25): this round is complete and its three "Still open" items shipped - note-time drag (docs/33), region move (edit::moveLoopRegion) and editable effect tabs (docs/115/116). Not a live resume.**


**Status: all four open items from the last round are done and verified.** Three items from the original
six remain partly unexercised, and they are named at the foot of this file rather than implied.

## Done this round

### 4. Per-track GAIN — restored, and the regression was mine

The level bar lived on the right-hand rail. When the rail was deleted for the `N <instrument> <pan> [M][S]`
item, the bar went with it and **per-track gain had no control anywhere in the app** — while the build
stayed green and `--selftest-ui` kept passing. A control that has been deleted is invisible to every check
that only asks whether the app runs.

The row now reads `N  <instrument>  [level]  <pan pot>  [M][S]`, all inside the 236px column. The two pots
are 48px rather than 84/56 because both now have to fit beside the name and the buttons.

**The check that now exists to catch this class of defect** — `mixerRowSelfTest`, wired into
`--selftest-ui` — asserts two things, because the first alone would have passed on the broken version:

* the row's rectangles are all present, in that order, disjoint, and inside the column;
* the level bar's **value range** is 0..127, probed at its own left, middle and right pixels.

And it found a real bug immediately: the old mapping `(x - left) * 127 / width` **could never reach 127**
(the last pixel is `left + width - 1`, so it produced 126) and truncated everywhere else, so the control
could not be turned all the way up. Both pots now go through one `valueForX` on the rect's inclusive edges,
shared by the drag, the drawn dot and the check:

```
mixer row: present=1 order=1 levelBeforePan=1 panBeforeMute=1 mSDisjoint=1 insideColumn=1 noOverlap=1
mixer row: PASS: the row reads N <instrument> [level] <pan> [M][S], all inside the column
mixer row level: track=1 before=-1 atLeft=0 atMiddle=62 atRight=127
mixer row level: PASS: the bar spans 0..127 in the Player's own units
```

### 1. Region repeat counts — clicking the `#x` badge changes it

The badge is now the control, as it was in the Win32 shell: a press on it cycles the count through
`{2,3,4,6,8,16,32,64,256}` with Shift reversing, and a press on the block itself selects the track. The
region's **MODEL** ticks are carried alongside the music-timeline ticks it is drawn at, because
`setLoopCount` matches on `(track, startTick, endTick)` and those are two different numbers — swapping them
would silently rewrite a different loop's count. The write goes through `applyModelChange`, so it joins the
undo stack like every other edit.

### 5. Track selection — the region block is the target

Was: a press anywhere on the row selected the track, including empty space beside the part. Now the badge,
the block and the note texture select; empty row space does not.

### 7. The effect rack — built

`ui/effect_rack_view.{h,cpp}`. Content above, `QTabBar` **last** in a `QVBoxLayout`, so "tabs at the
bottom" is a layout fact rather than a paint offset that can drift.

* **Main** (page 0): every effect the selected track touches, one lane each.
* **one tab per INSERTED effect**, beside Main. Inserted means `effectRack().inUse`; `on` (still in force
  at the end of the track) is a different question and does not create a tab.
* each of those pages shows the effect's **values** and its **lane envelope**, and they share the one
  `TimelineScale`, so this pane matches the zoom of the two above it.
* `LaneCanvas` is one class for both page kinds, so the two cannot draw the same curve differently — and
  the drawing follows `ui/effect_lanes_view.cpp` deliberately, because a lane that looked different in two
  panes would be a second opinion about one line.

The rack **replaces** the bare lanes pane in the editor: the Main tab IS what that pane drew, so keeping
both would put one set of curves on screen twice.

**The pane-order bug that came out of that, and it was a good one.** Detaching the lanes view was not
enough: the View menu's `menu.view.lanes` toggle (checked by default) called `lanes_->setVisible(true)`, and
a hidden child of a `QSplitter` that is later shown gets **re-inserted at index 0**. The screenshot showed
lanes, arrangement, notation, rack — the whole editor rotated by one. The toggle now drives the rack, which
is what the item names, and the lanes object is parented to the window rather than the splitter so nothing
can reveal it.

## Verification at the end of this round

* `ninja -C build-ui` — **clean, zero warnings**;
* `ctest --test-dir build-ui` — **44/45**; `overlay_voice` the only failure and **pre-existing** (the last
  commit `fe011d2` is exactly that crossfade, so the test may be stale);
* `--selftest-ui` — `ui self-test: PASS`, including the two new checks above;
* `--selftest-transport`, `--selftest-edit`, `--mml-click`, `--mml-spans` — no FAIL lines;
* `--ui-strings` — `45 of 45 resolved PASS` in **both** `en` and `ja`; catalogs are **490 keys**, identical
  key sets, enforced by `locgen` at build time and `loc_catalog` (3451 checks, 0 failed);
* one build tree, one `akseq-qt.exe`, **no stray processes**;
* every visual claim was also checked by looking at a screenshot.

The rack, as measured:

```
effect rack: track=1 tabs=5 expected=5 mainTab='Main' mainLanes=4
effect rack: PASS: one tab per inserted effect beside Main
effect rack page 1: tab='Volume' lanes=1 values='0:127   0:95   0:56   24:27   ...'
effect rack page 2: tab='Pan' lanes=1 values='0:20'
effect rack page 3: tab='Vibrato' lanes=1 values='delay 72   rate 1   shape 6   depth 15'
effect rack page 4: tab='Reverb' lanes=1 values='0:10240'
effect rack: PASS: every tab is named for an inserted effect
effect rack: PASS: every page shows values, a lane, or says why not
```

## The finding that matters: note-time dragging is refused on every FF7 song

`moveNoteStart` has 356 checks behind it — and until this round it had **zero callers in the UI**. That is
the shape of "green tests, feature does nothing", so the drag was finally driven end to end through the
view's own pick-and-commit path. The check works; what it found is the point.

```
note drag: 1401 notes in the layout
note drag: the branch/loop guard refuses the track, so no note can be moved in time - LIMITATION
```

The core's own words, from `moveNoteStart`:

> `UnsupportedValue: moveNoteStart: track 1 carries a branch or a counted loop, which addresses the stream`
> `by byte offset; moving a note would reorder the bytes those offsets point at`

**Every FF7 track carries `0xC8`/`0xC9` loop markers**, so the guard refuses all of them and no note in this
song set can be moved in time. The guard is correct — moving a note really does reorder the byte stream
those offsets point at — so this is a limitation of the edit, not a bug in the drag. It is reported as such
rather than left as a control that silently does nothing.

**A relaxation was tried and reverted.** Letting the note's new delta be a non-table value within a
one-tick tolerance made `moveNoteStart` accept notes it used to refuse, and **95 of the 367 checks failed**
because `tickAfter` no longer agreed with the pair's conserved sum. The looser rule is a different
contract, not a bug fix, and changing a tested contract to make a UI check go green is the wrong trade. The
revert is recorded in the source beside the loop it restores.

### Also corrected: my own earlier numbers were wrong

Earlier rounds reported "87 moves across 121 delta pairs, 55 admitting none". The sweep's own line is
authoritative and corrects that:

```
sweep: 121 delta pairs, 55 with no reachable move, 87 moves verified
```

So **55 pairs admit no move** and **87 verified moves** — and `116` of the `121` pairs admit at least one
move once the five unpairable pairs are removed. Those are three different counts of three different things,
and conflating them is how "the drag is basically impossible" got reported when the truth is narrower and
more specific: the refusal is the branch/loop guard.

## Verification at the end of this round

* `ninja -C build-ui` — **clean, zero warnings**;
* `ctest --test-dir build-ui` — **44/45**; `overlay_voice` the only failure and **pre-existing** (the last
  commit `fe011d2` is exactly that crossfade, so the test may be stale);
* `--selftest-ui` — `ui self-test: PASS`, including the mixer-row, effect-rack and note-drag checks;
* `--selftest-transport`, `--selftest-edit`, `--mml-click`, `--mml-spans` — no FAIL lines;
* `--ui-strings` — `45 of 45 resolved PASS` in **both** `en` and `ja` (490 catalog keys, identical key sets,
  enforced by `locgen` at build time and `loc_catalog`: 3451 checks, 0 failed);
* one build tree, one `akseq-qt.exe`, **no stray processes**.

The checks, as measured:

```
mixer row: PASS: the row reads N <instrument> [level] <pan> [M][S], all inside the column
mixer row level: track=1 before=-1 atLeft=0 atMiddle=62 atRight=127
mixer row level: PASS: the bar spans 0..127 in the Player's own units
effect rack: track=1 tabs=5 expected=5 mainTab='Main' mainLanes=4
effect rack: PASS: one tab per inserted effect beside Main
effect rack: PASS: every tab is named for an inserted effect
effect rack: PASS: every page shows values, a lane, or says why not
```

## Still open — stated plainly

1. **Note-time dragging cannot be unlocked without a core change.** It needs the branch/loop guard relaxed
   in a way that keeps `tickAfter` consistent with the pair's conserved sum, which is a design task with a
   367-check contract attached, not a UI change.
2. **Region blocks are not re-positionable in time.** The badge changes the COUNT, which is what `#x` is
   for; moving a region's start needs the same delta redistribution applied to the `0xC8`/`0xC9` pair.
3. **The effect rack's per-effect pages cannot EDIT values.** They display them, which is what was asked.


## Traps recorded

* **`python -c @"..."@` with `'''` inside corrupts the script.** PowerShell mangles the triple quotes; the
  edit dies with `SyntaxError`, sometimes AFTER an earlier replacement in the same command already landed.
  Write the Python to a `.py` file. This cost a whole turn.
* **`Start-Process -NoNewWindow` changes the working directory**, so a RELATIVE song path fails with
  `chain: lo…` and the app opens with no song. Several "the regions vanished" readings were that — an empty
  app — not a bug. `Start-Process -ArgumentList` also mangled the positional path; `& $exe @args | Out-File`
  works.
* **A window closed via `CloseMainWindow()` discards stdout.** Use `--screenshot`, which makes the app exit
  by itself and flush.
* **A stray `akseq-qt` locks `ui\akseq-qt.exe` and the link fails with `LNK1104`.** `CloseMainWindow()` is
  the app's own quit path and is safe; do NOT kill it.
* **A `QSplitter` child that is hidden and later shown re-enters at index 0.** Detaching a pane means
  re-parenting it, not just hiding it.
* **`locgen` rewrites a generated header, but `ctest` will not necessarily relink the test that includes
  it.** `loc_catalog` failed with "the table contains 'status.loopcount'" purely because it was stale;
  `ninja loc_catalog` fixed it. Rebuild before believing a gate.
* **`tools/devshell.ps1` is required** (cl, cmake, ninja, ctest, Qt `bin`).
* **Never launch the exe through a `.cmd`**, and check `Get-Item <exe> -Stream Zone.Identifier` first.
