# 27 — One bar, one scale: done
> **HISTORICAL (verified 2026-10-25): complete; kept as the record of the shared-axis / one-playhead round. Its own movement-verified section is authoritative; ignore the stale "not verified" line at the end.**


Supersedes the "STILL BROKEN" section of the earlier version of this file. The one-bar request is now
working and verified by screenshot **and** by counters.

## The user's request

> "the sequencer divider shouldn't be unique to the divider for the timeline, they should be one divider
> synced together. The zoom and scale of the timeline / piano roll sequencer and effects pane should all be
> the exact same pane, as such the position indicator should be one long bar across the entire screen and
> not unique. There should be no deviations between any of them"

## The measurement, at the end of this round

```
timelineOrigin   arrangement=236 pianoRoll=236 aligned=PASS
paneScales       arrangement=0.050000 pianoRoll=0.050000 rack=0.050000 shared=0.050000 inSync=PASS
oneBar           tick=0 tickSets=1 paints=24 drawn=24 noTick=0 offscreen=0 size=1854x1031 barX=236 visible=yes
```

All three panes at **exactly** 0.050000, tick 0 at x=236 in every one, and one overlay drawing the bar.

## Why the overlay did not appear — four causes, all real

The bar was invisible for a whole round and **two consecutive screenshots came out byte-identical**
(`2157E95A…`), which is what proved the edits had no visual effect at all. Finding it needed counters in the
geometry report, because a screenshot cannot distinguish "never told a tick" from "never asked to paint"
from "painted onto a widget with no size":

| # | Cause | Fix |
|---|---|---|
| 1 | `playhead_->raise()` ran at construction, before `hostLayout->addWidget(verticalSplit_)` — and a layout-managed widget is stacked ABOVE its siblings, so the splitter covered the overlay | `raise()` again after the layout takes the splitter |
| 2 | The halo was `theme_.playhead.darker(160)` at alpha 150 drawn WIDER than the bar — against these dark panes that paints a near-black stripe which swallows the bar | the marker's own colour at alpha 64 |
| 3 | The overlay was never told a tick: `tickSets=0`. It starts at −1 and draws nothing for a negative tick, and the transport poll only pushes a tick when it CHANGES and is gated on a player existing — so a freshly loaded song sitting still left it at −1 | pushed the current tick at load, from `refreshTimelineScale` |
| 4 | **`timelineHost_` was never added to any layout.** `mainStack_->addWidget(verticalSplit_)` still put the SPLITTER in the stack, so the host stayed at its default `100x30`, unparented and never shown — and the overlay inside it could never be shown however correct it was | `mainStack_->addWidget(timelineHost_)`; the splitter lives inside the host |

Cause 4 is the one that mattered, and it was invisible in the source: every line of the wiring looked right.
The counter `host=100x30` against `asked=1754x931` is what named it.

**Lesson worth keeping:** add the counter FIRST. Five rounds were spent reading source and reasoning about
stacking when one line of counters would have pointed at an unparented container immediately.

## The 0.19% "deviation" was my own measurement, not the zoom

The roll previously read `0.049906` against the axis's `0.050000`. That was `rollWidth / lastTick` — a ratio
over the layout's OWN tick span, which differs from the axis's because the axis counts unrolled loops and
the layout does not (11520 against 9598). The core is handed `options.pixelsPerTick` and uses it **verbatim**,
so the scale the roll draws at always WAS the axis's.

Reporting the derived ratio as "the pane's scale" measured the wrong quantity and turned an exact agreement
into an apparent 0.19% defect. The report now compares the scale each pane was **told**, and all three are
exactly equal. The two tick spans stay in the report because they are worth knowing — they are simply not a
zoom, and they have no business being compared between panes.

## What else landed

* **The roll draws on the shared axis.** It derived its zoom from its own width (`ticksToPixels = rollWidth
  / lastTick`), so it was **17x out of step**. `PianoRollOptions` gained an explicit `pixelsPerTick`; passing
  a width provably cannot work because the two spans differ. Two attempts to back-solve the width failed
  before this.
* **A 58-pixel click offset.** The core reserves `kMarginLeft = 58` for its SVG page; the paint used one
  basis and the hit-test used another, so **the rectangle you click sat 58px right of the note you see** —
  and since notes are painted from those rectangles, both were displaced. That is "notes should only be
  highlighted when clicked" failing in the nastiest way: clicking empty space highlighted a note. The
  layout's x is now authoritative and re-based on the widget body once.
* **Piano roll notes are one straight colour**, per the user's instruction; the gradient applies only at
  ≥9px tall and ≥4px wide, because below that it was dithering on a 1-2px block.
* **The panes no longer draw their own indicator.** The arrangement's was hardcoded to tick 0 and never
  updated, so it sat at the left edge for whole sessions; the rack had none at all.
* **`menu.view.rack`** added in both catalogs. The View toggle had been relabelled to drive the rack but its
  text still read "Effect lanes" — the pane that was superseded.

## Collateral damage from this round, and the repair

Deleting the notation's playhead block took `ensureStaticCache()` **and its blit** with it: the block was
inside the cache-miss branch of the painter, so the pane became solid black with only the tick marks drawn
on top. Restored, with the painter closed before `ensureStaticCache` (it constructs its own `QPainter` on
the pixmap; two painters on one device is undefined behaviour) and reopened after the blit for the drag
preview.

**"Delete the per-pane playhead" is not a self-contained edit.** It is worth a screenshot of its own.

## Verification at the end of this round

* `ninja -C build-ui` — **clean, zero warnings**;
* `ctest --test-dir build-ui` — **44/45**; `overlay_voice` the only failure and pre-existing;
* `--selftest-ui`, `--selftest-transport`, `--selftest-edit`, `--mml-click`, `--mml-spans` — **0 FAIL lines**;
* `--ui-strings` — **45 of 45 in both `en` and `ja`** (493 catalog keys, `locgen` complete in both);
* one build tree, one `akseq-qt.exe`, **no stray processes**;
* the bar verified by screenshot **and** by counters, not by a green check.

## The bar's movement — VERIFIED

The last unverified claim about the bar was that it *follows* the position. Every reading so far came from a
song sitting still, because nothing obvious on the command line moves the playhead.

**The flag already existed.** `ui/main.cpp` has had `--play` (calling `startPlaybackForCheck()`) all along; I
did not find it, wrote an environment-variable autoplay hook instead, and that hook never even applied
because a patch assertion mismatched. Reading the option list before inventing a mechanism would have saved
the whole detour.

With the real flag, under `--play --exit-after 6000`:

```
oneBar    tick=59 tickSets=17 paints=30 drawn=30 noTick=0 offscreen=0 barX=239 visible=yes
playing=1 tick=173/9792  1.22s/80.78s  audio="WASAPI 48000 Hz stereo"
```

`tickSets=17` and `barX` moved off tick 0's 236, with the audio device live. The transport reports a larger
tick than the last poll recorded because the report is captured at 1200 ms and the transport keeps running —
which is the correct behaviour, not a disagreement: the screenshot taken at 5000 ms shows the bar further
along, past the measure-1 line in all three panes at once.

## The bar does NOT span the transport ribbon

It spans the editor area — everything below the ribbon, from the top of the arrangement to the bottom of the
effect rack — because that is the region the panes occupy. The user said "across the entire screen"; if they
meant literally through the menu bar and transport, that is a further change and should be confirmed rather
than assumed, since a bar cutting through the New/Open/Save buttons would be a different design.

## Still open

1. **The bar's MOVEMENT is not verified.** It is fed from all three places the tick is set, and the
   transport poll pushes every 16ms while playing, so the wiring is complete — but no run has been watched
   moving. `tickSets=1` is a still song. A capture taken mid-playback would settle it.
2. **Region blocks are not draggable.** The `#x` badge cycles the repeat count; moving a region's start
   needs the same delta redistribution applied to the `0xC8`/`0xC9` pair.
3. **Note-time drag is refused on every FF7 track** — `moveNoteStart`'s branch/loop guard, which is correct.
   Unlocking it needs a core change that keeps `tickAfter` consistent with the pair's conserved sum; a
   relaxation was tried and reverted when 95 of 367 checks failed.
