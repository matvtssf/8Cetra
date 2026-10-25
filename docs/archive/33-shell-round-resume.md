# 33 — The shell round: the layer `shell.h` declared and `shell.cpp` did not define
> **HISTORICAL (verified 2026-10-25): the shell round completed; its ctest 47/47 is from 2026-10-10 and the tree now registers 173 tests (2026-10-25). The H1 numbering is fixed below.**


**Status: the tree builds, links, and every check passes except one pre-existing defect that is named at the
foot of this file.** This round did not add a feature; it finished one that had been started and left
half-written, and then fixed the four defects that finishing it exposed.

## The finding, stated exactly

`ui/shell.h` declared about forty `MainWindow` methods that `ui/shell.cpp` did not define:

```
shared axis      timeline_ (a TimelineScale), refreshTimelineScale, resolveTimelineScale
the view         applyStoredViewSettings, saveViewSettings, storedViewIsFit, storedViewPixelsPerTick
the window       restoreWindowGeometry, saveWindowGeometry, screenRects, activeSettingsPath,
                 readableSettingsPath, settingsPathReport, closeEvent
the follow       followPlayhead, followSelfTest, contentNoteRange
the panes        refreshExpandedForViews, pushTrackInstrumentNames, refreshEffectRack,
                 layoutPlayheadOverlay, programAtPlayhead
edits            onRegionRepeatRequested, onRegionMoveRequested, onReverbPresetChange,
                 enterMmlEditMode, leaveMmlEditMode, applyMmlEdit, setMmlRim
the checks       hScrollForCheck, hZoomForCheck, scaleForCheck, scaleIsFitForCheck,
                 openSongByIndexForCheck, seekWiringSelfTest, timelineSeekSelfTest,
                 seekAccuracySelfTest, seekHoldSelfTest, mixerRowSelfTest, effectRackSelfTest,
                 noteDragSelfTest, auditionSelfTest, viewPersistenceSelfTest, aramFigures, runningDriver
```

`ui/shell.cpp` compiled and the LINK failed with six unresolved symbols, so **every check flag in
`ui/main.cpp` was unreachable and the application could not be built at all**. A stray `}` also closed
`namespace akseq::ui` in the middle of the file, which put the entire `MainWindow` section at global scope and
produced a hundred cascading `'MainWindow': is not a class or namespace name` errors before anything real was
visible.

The new panes this round added were present and correct — `EffectRackView`, `PlayheadOverlay`, `ReverbDialog`,
`timeline_scale.h`, and all four consumers of the shared axis were finished — and `shell.cpp` was the only
thing missing. Nothing in the tree recorded that: `docs/26` and `docs/30` both describe this layer as working,
because at the time they were written it was.

## What was rebuilt, and how it was kept verifiable

Every definition is **appended in one block at the foot of `shell.cpp`** rather than spliced into the six
thousand lines above. The declarations were the spec; one block that reads end to end is worth more than forty
insertions into other people's functions, and this repository has already lost a round to a line-range splice
that silently deleted a class. Where an existing function had to call into the layer, the call is a one-line
edit at that function.

`TimelineScale` is allocated once in `buildUi` and never moved, because the panes take a `const` pointer and
`const_cast` it internally to write their own scroll into it — a temporary or a per-load object would dangle.

## The five defects finishing it exposed

Each was found by a measurement, not by reading the code.

**1. The instrument name covered the level bar (3px).** `ArrangementView::rowPartsFor` sized the name box as
`std::max(kNameMin, available)`, so the 56px floor ran past the 47px the other four parts leave in a 236px
column. Found by `mixer row: noOverlap` — the check that asserts the parts are DISJOINT, which no check of
their order could see. Fixed by taking the available width and letting the painter elide, which is what
`Qt::ElideRight` was already doing with the rect it was given.

**2. The Songs tab — the DEFAULT tab — still said "no song is loaded" after a song loaded.**
`refreshSongPanel` was called by a rail change and by the Open dialog's own path, and by nothing else, so a
song opened from the command line, from the song list or by an FF4 import left the panel on its empty state.
The screenshot is what found it: a loaded song in the status bar beside a panel insisting there was none.

**3. The fit never resolved, and the one-bar overlay covered 100x30.** `resolveTimelineScale` refuses to fit to
an unmeasurable pane (the 100x30 default would make every tick a thousandth of a pixel) and retried eight
times — all of them before Qt had laid anything out. The axis therefore stayed at `TimelineScale`'s
one-pixel-per-song fallback, and every pane agreed about it, which is exactly why `paneScales ... inSync=PASS`
did not catch it. The same event-ordering mistake left the overlay at its unlaid-out size:
`layoutPlayheadOverlay` was called from `MainWindow::resizeEvent`, which fires BEFORE the children are laid
out. Two fixes: the fit is retried from the 16ms poll until it resolves, and `timelineHost_` gets an event
filter on its own `QEvent::Resize`. The measured before and after:

```
before  sharedAxis ... body=1 ppt=0.000100 fit=1
        oneBar tick=0 barX=236 visible=no paints=39 drawn=0 earlyOutOffscreen=39 covers=100x30
after   sharedAxis origin=236 span=10048 body=1295 ppt=0.128881 scrollX=0 fit=1 chosen=0
        oneBar tick=0 barX=236 visible=yes tickSets=1 paints=36 drawn=36 earlyOutOffscreen=0 covers=1554x881
```

**4. The arrangement was fed the UNROLLED sequence, so it had no region blocks left to draw.**
`edit::loopRegions` reads the model's `0xC8`/`0xC9` markers, and the unroller CONSUMES the markers it repeats —
so `loopRegions(expandedSeq_)` is empty by construction. Every row was blank to the right of the label column
while the layout, the row heights and the names were all still correct. The arrangement does not need the
unrolled events: it is given the unrolled TIMELINE by pointer and places each model region on the music axis
itself, through `musicTickForOffset` — which is why it takes both a sequence and a timeline. The notation and
the rack take the unrolled form; the arrangement takes the model.

**5. A settings write to an unwritable `%APPDATA%` lost the user's view silently.** The candidate list has
carried a portable fallback beside the working directory all along and only the READ used it. Each candidate
is now tried in order and the first that accepts a write becomes the session's path, so the file that is
written is the file that is read back. This is what makes the persistence check measure the round trip rather
than the environment's permission to use one particular folder.

## Verification, as measured

* `ninja -C build-ui` — **clean, zero warnings** in `ui/`;
* `ctest --test-dir build-ui` — **47/47**;
* `--selftest-ui` — exit 0, **0 FAIL**, including the checks that were previously unreachable:

```
mixer row: PASS: the row reads N <instrument> [level] <pan> [M][S], all inside the column
mixer row level: PASS: the bar spans 0..127 in the Player's own units
effect rack: track=1 tabs=5 expected=5 mainTab='Main' mainLanes=4
effect rack: PASS: one tab per inserted effect beside Main
note drag: PASS: a note was moved in time through the view's own path
audition: PASS: the piano key's click is connected in this window
audition: PASS: the click started a note through the Playback
seekWiring:   handlerInstalled=1 moved=1 landed=4522 was=0 tickMax=10048 -> PASS
timelineSeek: clickedX=237 wantTick=10048 playhead=10048 was=4522 -> PASS
seekAccuracy: checked=4 drifted=0 -> PASS
seekHold: target=6698 displayed=6698 again=6698 barTick=6698 -> PASS
follow: inside tick=2512 held=1 PASS / far tick=10048 scrolled=1 PASS / back tick=0 PASS
viewPersistence: PASS: the file carries the zoom this session chose
```

* `--selftest-transport`, `--selftest-edit`, `--mml-click` — exit 0, 0 FAIL;
* `--ui-strings` — **45 of 45 resolved PASS** in **both** `en` and `ja`; the catalog is **532 keys**, identical
  key sets, enforced by `locgen` at build time and by `loc_catalog` (3735 checks, 0 failed);
* the pane geometry, from `--report`:

```
paneScales arrangement=0.128881 pianoRoll=0.128881 rack=0.128881 shared=0.128881 inSync=PASS
timelineOrigin arrangement=236 pianoRoll=236 aligned=PASS
effectRack tabs=1 current=0 lanes=0 pages=1 track=0
noteOrder: keyLow=21 keyHigh=108 rowHeight=5 selectedTrack=-1 drawn=2821 -> CONSISTENT, ALIGNED
```

* screenshots inspected: the Songs tab (detail panel populated), the Sequencer tab (rows
  `N <instrument> [level] <pan> [M][S]`, region blocks per track, the ONE orange playhead spanning the
  arrangement, the notation and the rack, the rack's `Main` tab at the BOTTOM with its empty-state guidance),
  and the transport ribbon (green engaged Loop, orange Reverb, no Snap, the ADSR/VOL/FULL switcher beside 24
  numbered meters);
* one build tree (`build-ui`), no stray `akseq-qt` processes.

`tools/verify_checks.ps1` was added so the whole battery is one command whose output is a verdict rather than
an impression.

## Open, stated plainly

1. **`--mml-spans` exits 1**: `overlaps=1143 gaps=0 FAIL: spans overlap within a track`. **Pre-existing and
   unchanged** — `docs/17` records the same 1143 spans and the round that made this flag honest by letting it
   exit non-zero. It is a real defect in the MML span tiling, not a regression, and it needs its own round.
2. **`EffectLanesView` is still constructed and hidden.** The rack replaced it, and the View-menu toggle now
   drives the rack, but the object is still created and kept so a hidden child can never re-enter the
   splitter's layout. It could be deleted outright once nothing links to it.
3. **The region gestures are wired but not yet checked end to end.** `regionRepeatRequested` and
   `regionMoveRequested` now reach `onRegionRepeatRequested` / `onRegionMoveRequested`, which write through
   `edit::setLoopCount` and `edit::moveLoopRegion` and join the undo stack. What is missing is a self-test that
   drives the badge click and the drag through the pane and reads the model back — the shape
   `noteDragSelfTest` has. `regionDragCheck()` already exists for it.
4. **The reverb dialog's provenance is not carried.** `ReverbDialog` can say "derived from the FF4 echo" and
   the delay it was matched on; nothing in the model records either, so an FF4 import is reported as derived
   from the driver id alone and the delay is passed as 0.
5. **`--report` prints at 1200 ms**, which is before the first layout in a fresh window. The pane lines are
   correct by then in practice (the fit is resolved from the poll), but a report taken earlier would show the
   unlaid-out defaults. Not a defect in the app; a trap for anyone reading an early report.

## Traps recorded, each of which cost time here

* **`& $exe @args` inside a `.ps1` captures NOTHING from this GUI-subsystem executable**, so seven checks
  reported an empty log and a blank exit code while the app was running correctly. Use
  `Start-Process -Wait -NoNewWindow -RedirectStandardOutput <file>`.
* **`Start-Process -ArgumentList @('--flag', $pathWithSpaces)` splits the path**, so the app started with no
  song and the check measured the empty state. Quote any argument containing a space by hand.
* **An early `return` in an overridden `eventFilter` swallows every other watched object.** The
  `timelineHost_` branch was appended after `if (watched != menuBarForStrip_) return ...;` and was therefore
  dead code; the overlay kept its 100x30 geometry for the whole session.
* **`MainWindow::resizeEvent` fires before the children are laid out.** Anything that measures a child from
  there reads that child's previous size — in a fresh window, the 100x30 default.
* **A retry loop with `QTimer::singleShot(0, ...)` runs entirely before the first layout**, so "retry until
  measurable" resolved to "give up eight times in a row". Drive it from something that ticks.
* **A stale generated header will fail `loc_catalog` after a catalogue edit** unless the test is relinked;
  `ninja -C build-ui loc_catalog` is the fix, and a green `ninja` build is not always enough.
* **`git show HEAD:ui/shell.cpp` is not a source of truth for this tree.** The committed `shell.cpp` predates
  every feature described in `docs/26` and `docs/30`, so comparing against it says "missing" about things that
  were never committed at all.
