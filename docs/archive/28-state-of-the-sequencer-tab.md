# 28 — Where the sequencer tab stands
> **HISTORICAL (verified 2026-10-25): this is the sequencer tab's 2026-10-09 state snapshot. Its open items are closed (moveLoopRegion exists; the note-drag path is verified in docs/33) - do not read it as current state.**


Round summary. Written to be read instead of re-deriving the state from the source.

## Verified working

| The user's item | State | Evidence |
|---|---|---|
| One position indicator, not one per pane | **Done** | `oneBar tick=59 tickSets=17 drawn=30 barX=239 visible=yes`; the arrangement's old indicator was hardcoded to tick 0, the rack had none |
| It follows the transport | **Done** | `--play`: `tickSets=17`, `barX` moved off 236, `playing=1 tick=173 audio="WASAPI 48000 Hz"` |
| Timeline / piano roll / rack at the same zoom | **Done** | `paneScales arrangement=0.050000 pianoRoll=0.050000 rack=0.050000 shared=0.050000 inSync=PASS` — **exact** |
| Left columns aligned to the track column | **Done** | `timelineOrigin arrangement=236 pianoRoll=236 aligned=PASS`, tick 0 at the same x |
| Piano roll bars one straight colour | **Done** | verified by screenshot |
| Track rows `N <instrument> <pan> [M] [S]`, one column, right rail gone | **Done** | all 16 names resolve; the level bar came back into the row when its loss was found |
| `#x` repeat badge + one block per repeat | **Done** | `regions count=99 firstBadge=#3 passesPainted=144` |
| Clicking the `#x` cycles the repeat count | **Done** | through `setLoopCount`, via the undo stack |
| Effect rack with bottom tabs | **Done** | `tabs=5 expected=5 mainTab='Main' mainLanes=4`, every page non-empty |
| Per-track gain | **Done** | restored; `mixer row level atLeft=0 atMiddle=62 atRight=127` |
| Measure numbers in the timeline header | **Done** | both rulers |
| Piano roll left side is a keyboard | **Done** | naturals, shorter accidentals, octave labels, sounding keys highlighted |

## Open, with the honest size of each

### 1. Region blocks are not draggable — needs a NEW CORE PRIMITIVE

There is no `moveLoopRegion`. `akseq/edit/loop_regions.h` has exactly two operations: `loopRegions()` to read
and `setLoopCount()` to change a count. Moving a region's start means redistributing delta time between the
`0xC8` byte's position and its predecessor's, and moving the `0xC9` by the same amount — the same
conserved-sum reasoning `moveNoteStart` uses, applied to two bytes instead of one, with the added constraint
that every event BETWEEN them must keep its relative offset.

That is a real piece of work with its own sweep test, not a UI change. Attempting it in the tail of a round
would produce exactly the kind of half-verified primitive this project has already been burned by.

**What should happen next:** write `moveLoopRegion(Sequence&, const LoopRegion&, std::int32_t newStartTick)`
in `core/src/edit/loop_regions.cpp`, mirroring `moveNoteStart`'s structure including the `reorderable()`
guard and the `Result<…>` shape, then a sweep test over the reachable distances, then wire the drag. The
drag itself is easy once the primitive exists — `ArrangementView` already has `Drag::Level` and `Drag::Pan`
with `applyMixerDrag` as the pattern to copy.

### 2. Note-time drag is refused on every FF7 song — a CORE CONTRACT question

`moveNoteStart` refuses any track carrying a branch or a counted loop, and **every FF7 track has `0xC8`/`0xC9`
markers**. The guard is correct: moving a note reorders the byte stream those offsets point at.

A relaxation was tried — letting the note's new delta be a non-table value within the layout's own one-tick
tolerance — and **95 of the test suite's 367 checks failed**, because `tickAfter` no longer agreed with the
pair's conserved sum. It was reverted. The looser rule is a different contract, not a bug fix.

**What should happen next:** decide whether the contract is "a move conserves the pair's sum exactly" (then
note dragging is unavailable on looped tracks and the UI must say so, which it now does) or "a move may
re-quantise the note's duration within the layout's tolerance" (then the sweep test's assertions are what
need rewriting, deliberately, with the change documented). This is a design decision, not a bug.

### 3. The bar spans the editor, not the whole window

It covers everything below the transport ribbon. "Across the entire screen" would mean drawing through the
menu bar and transport buttons, which is a different design; it should be confirmed before being assumed.

## Traps that cost time this round

* **`--play` already existed.** `ui/main.cpp` has had it (calling `startPlaybackForCheck()`) the whole time.
  I invented an environment-variable autoplay hook to verify the bar's movement, and that hook never applied
  because a patch assertion mismatched. **Reading the option list first would have saved the entire detour.**
* **`python -c @"..."@` with a backtick inside is mangled by PowerShell.** `` `raise()` `` became
  `aise()`. Write the Python to a `.py` file under `scratch/`. Third time this class of failure has cost a
  turn.
* **Loose assertions in patch scripts.** `assert s.count(old) == 1` where the fragment occurs twice fails
  AFTER earlier replacements in the same script have already landed, leaving a half-patched file. Anchor on
  something unique, or verify the file after every script.
* **Two consecutive screenshots with identical hashes prove an edit had no effect.** That check cost one
  command and settled what five rounds of reading source had not.
* **Add the counter before theorising.** Four separate causes kept the bar invisible; `host=100x30` against
  `asked=1754x931` named the real one instantly — `timelineHost_` was never added to any layout.
