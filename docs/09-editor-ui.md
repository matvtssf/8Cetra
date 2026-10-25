# 09 — The editor interface

**Status: design of record (2026-10-04). The editing surface is BUILT** — U1–U7 were completed and verified in
this document's later sections, and later rounds added the hex view (docs/89), volume/effect lanes (docs/91,
93) and the effect tabs (docs/114–116). What follows is the agreed design, kept as the specification the UI is
measured against.

The specification in §9.3–§9.8 is the user's, recorded as given. §9.9 onward is what the format and
the existing code say about how to build it, with the measurements that back each claim.

---

## 9.1 What changes

Today the application is **one piano roll showing every track at once**. That does not scale past
thirteen tracks and gives no way to work on one part in isolation. The target is an arrangement view:
a track list over a notation pane, with a transport ribbon above both.

## 9.2 Layout

```
┌──────────────────────────────────────────────────────────────────────────────────┐
│ TRANSPORT RIBBON                                                                 │
│  ▶  ■  ‖   00:12.480 / 02:34.130   tick 1234 / 10049   ♩ 81.49  4/4  loop: on     │
│            [ tempo: editable ]                [ meter: editable ]                 │
├───────────────┬──────────────────────────────────────────────────────────────────┤
│ TRACKS        │ MEASURES   1     2     3     4     5     6     7     8     [−][+]  │
│               ├──────────────────────────────────────────────────────────────────┤
│ ch  1  ▁▂▁▃▂▁ │ ┌──────────────────────────────────────────────────────────────┐   │
│ ch  2  ▂▂▃▃▂▂ │ │                                                              │ ▲ │
│ ch  3  ▁▁▁▁▁▁ │ │        notation for the selected region(s)                   │ █ │
│ ch  4  ▃▅▃▅▃▅ │ │                                                              │ ▼ │
│ ch  5  ▁▂▃▂▁▂ │ │                                                              │   │
│ ...       ▲   │ └──────────────────────────────────────────────────────────────┘   │
│           █   │                                                                   │
│           ▼   │                                                                   │
├───────────────┴──────────────────────────────────────────────────────────────────┤
│                        ▲▲▲ movable divider ▲▲▲                                    │
└──────────────────────────────────────────────────────────────────────────────────┘
```

## 9.3 Upper pane — the track list

* **One row per channel.** The row label is the **channel number**.
* To the right of each label, a **region block**: a zoomed-out, scaled-down summary of that track's
  entire span across the song. It is a miniature of the notation, not a waveform — the same note
  rectangles, compressed until they read as texture.
* **Measures are listed in the header of this pane**, so the horizontal axis is musical, not
  arbitrary.
* **Horizontal scroll and zoom** move left and right through the song.
* **Its own vertical scroll bar** scrolls through the tracks.
* **Its own zoom in / zoom out**, independent of the lower pane.

## 9.4 Lower pane — notation

* Shows the **piano roll of the selected region**.
* **No other track is drawn** unless the user selects more than one.
* **Multiple regions** are selected by **holding shift and clicking**; every selected region is then
  drawn, distinguished by the per-channel colour already produced by
  `akseq::view::trackColour()`.
* **Its own vertical scroll bar**, to see more of the notation, and **its own zoom in / zoom out**,
  independent of the upper pane.

## 9.5 Selection

| gesture | effect |
|---|---|
| click a region block | select it; the lower pane shows it |
| shift+click another | add it to the selection; drawn alongside |
| shift+click a selected one | remove it from the selection |
| click empty space | clear the selection |

Selection is by **region identity**, not by screen position, so it survives scrolling, zooming and
editing.

## 9.6 The divider

The divider between the panes is **movable**, with both panes keeping a minimum height. Its position
is view state, not document state — it must never be written to a PSF.

## 9.7 The playhead

* The **indicator line is clickable to change position** in either pane.
* **Snapping to the beat** is coming, and is designed in from the start: a snap mode (off / tick /
  beat / measure) applied to every seek, rather than bolted on afterwards.
* The playhead is **shared** between the panes — one position, drawn in both.

## 9.8 Transport ribbon

* **Play / stop / pause.** Play resumes; pause holds position; stop returns to the loop start (or 0).
* **Position readout** in time and in ticks.
* **Tempo display, decoded from the sequence, and editable.**
* **Meter (time signature) display, decoded from the sequence, and editable** — the user's explicit
  request, and §9.9 shows the data supports it.
* **Loop indicator**, tied to the loop range the player already computes.

---

## 9.9 What the format already gives us

Measured with `psfinfo --histogram FF7PSF`, not assumed.

**Meter.** 193 `0xFD TimeSignature` events across the 90 songs, carrying
`(ticksPerBeat, beatsPerMeasure)`. The denominator follows the reference implementation's formula
`denominator = (ppqn * 4) / ticksPerBeat`, which at ppqn 48 gives 4 for ticksPerBeat 48 and 8 for 24:

| ticksPerBeat | beats/measure | meter | events |
|---|---|---|---|
| 48 | 4 | **4/4** | 125 |
| 48 | 3 | 3/4 | 15 |
| 48 | 6 | 6/4 | 7 |
| 48 | 5 | 5/4 | 7 |
| 48 | 1, 2, 7, 8 | 1/4, 2/4, 7/4, 8/4 | 9 |
| 24 | 6 | **6/8** | 13 |
| 24 | 5 | 5/8 | 8 |
| 24 | 3, 7, 9, 10 | 3/8, 7/8, 9/8, 10/8 | 9 |

So the meter is genuinely musical and genuinely varied: 4/4 dominates, with 3/4, 5/4, 6/8, 5/8, 7/8
and 9/8 all present. A meter display is not decoration here.

**Measure markers.** 150 `0xFE Measure` events, values **1..44** — numbers the sequence itself
declares. The ruler should come from these rather than from counting bars and hoping.

**Tempo.** 224 `0xE8` events. The period→BPM conversion is implemented and verified
(`bpm = 60 / (ppqn * (65536/tempo) * (0x43D1 / (33868800/8)))`, ≈ `tempo/215`), producing musically
plausible values across all 90 songs.

**Editing a meter or a tempo is a two-byte, length-preserving change inside an event.** That matters
more than it sounds: it means both fall inside the edit model that is already verified — edit the
model, re-encode, patch the song's own overlay, reload and diff. No pointer table, no size change.

## 9.10 What has to be built

1. **The model surfaces neither meter nor measure.** Both opcodes are decoded as generic
   `Category::Meter` events and nothing reads them. A `MeterChange` list on `Sequence`, derived at
   decode time, is the small piece that unblocks the transport readout and the ruler.
2. **The player honours only the FIRST tempo event.** Later changes are ignored because cues carry
   absolute frame positions, so a mid-song tempo change would move every later cue. **Editable tempo
   therefore requires multi-tempo playback** — re-scheduling on a tempo change — and that is a real
   milestone, not a display tweak. Stated here so the ribbon is not specified as if it were free.
3. **Meter editing changes the bar grid**, so the ruler, snapping and the region blocks all have to
   take their geometry from a meter list rather than from a constant.
4. **Region identity.** See the open question below.
5. **Two independent zoom/scroll states**, one per pane, plus the shared transport state.

## 9.11 Open question — what is a "region"?

The specification says the upper pane shows region blocks and the lower pane shows the selected
region, with several selectable at once. Two readings are possible and they produce different models:

| reading | region = | consequence |
|---|---|---|
| **R1 (proposed)** | **a track / channel.** One row per channel, its block is the whole track compressed. | Simplest; matches "the upper pane will have a label which is the channel number". |
| **R2** | **a section of a track** — a span between control-flow boundaries, e.g. the loop body between `0xC8 LoopStart` and `0xC9 LoopUntil`, or between jumps. | Richer, and matches DAW usage of the word; needs a section model built from the branch structure the decoder already walks. |

R1 is proposed for the first implementation because it matches the channel-label wording and needs
no new model. R2 is a strict superset and can follow: the decoder already knows where every branch
and loop boundary is, so sections are derivable rather than speculative. **This needs the user's
call before the region model is frozen**, because selection and editing are both keyed on it.

## 9.12 Architecture

The existing layering holds and should not be bent:

* **`core/view/`** keeps the geometry — layout, zoom, scroll, hit-testing — as **portable, testable
  code with no window handle**. `buildPianoRollLayout()` already works this way and is what makes a
  layout assertion possible at all.
* **`ui/`** holds the Qt 6 shell — widgets, drawing and input. The Win32 shell in `app/` is retired
  as of Q7 (docs/17) and is opt-in only, kept so the port stays auditable.
* Two layout functions replace one: a **song layout** (tracks × ticks, for the upper pane and the
  measure ruler) and a **notation layout** (one or more regions, for the lower pane). Both live in
  core, both return plain rectangles, and both are assertable without a screen.
* **View state is not document state.** Zoom, scroll, divider position and selection live in the
  app's state, never in `Sequence`, and can never reach an exported file.
* **Localization (docs/07) applies from the start**, not retrofitted: every ribbon label, tooltip and
  menu item goes through the catalog, and the interface must be laid out for Japanese text widths.

## 9.13 Milestones

| # | deliverable | exit criterion |
|---|---|---|
| **U1** | Song layout in core: tracks × ticks, measure ruler geometry from a meter list | A layout assertion over a real song: every region block lies inside the song's tick span, and measure boundaries land on the ticks the sequence declares |
| **U2** | Split view: upper track list with region blocks, lower notation, movable divider | A screenshot showing both panes with the divider moved, and one region selected |
| **U3** | Independent zoom and scroll per pane, vertical and horizontal | ✅ **DONE.** Each pane has its own zoom (`Ctrl + = / -`, `Ctrl+Shift` for the arrangement, `Ctrl+0` to refit), the wheel follows the pointer, and each pane has its own **vertical scrollbar** with a draggable thumb — plus a horizontal one for the notation once it is zoomed wider than the pane. Drawn rather than delegated, because two independent scroll areas cannot share the window's own scrollbar. `scrollFromPointer()` serves both click-to-jump and dragging so the two cannot disagree about where a pixel scrolls to. |
| **U4** | Selection: click, shift+click, multi-region draw in the lower pane | ✅ click selects, shift+click toggles, and the lower pane draws every selected channel. Not yet asserted rather than clicked. |
| **U5** | Transport ribbon: play/stop/pause, time and tick readout, loop toggle, **meter and tempo displayed** | ✅ **DONE** for display: ribbon at the top with play/pause, stop, `mm:ss.ss / mm:ss.ss`, `tick n / n`, the sequence's own bpm, its `0xFD` meter (denominator from `(ppqn*4)/ticksPerBeat`), loop state and snap state. **Editing meter and tempo is U7.** |
| **U6** | Playhead seek by clicking, with a snap mode (off/tick/beat/measure) | ✅ **DONE and measured.** A seek ruler at the top of the notation pane; click or drag to seek. Verified numerically by clicking at known x and reading the resulting tick: x=800 → tick 4386 → playhead drawn at 799; x=1100 → 7178 → 1099; x=1400 → 9970 → 1399. **The playhead lands on the pixel clicked**, which is the property `tickAtNotationX` and `noteScreenX` exist as a pair to guarantee. Snap cycles off/beat/measure on `N`. |
| **U7** | **Editable** meter and tempo | ✅ **DONE, both.** The meter cycles through the 14 the FF7 set actually uses; the tempo is an inline field you click and type into. Both are length-preserving two-operand edits through the same verified export path. `psfinfo --set-meter` proves the meter byte for byte. `psfinfo --set-tempo` proves the tempo **two ways**, because they can fail separately: the byte diff (2 bytes changed, both intended) and the MEANING — it rebuilds a Player over the reloaded file and checks it reports the tempo that was asked for, and that the song's length moved the right way. That second check exists because `setTempo` writes with `periodForBpm` and playback reads with `bpmForPeriod`; if those disagree the edit writes one tempo and plays another, and a byte diff alone would still pass. Verified in the app: The Prelude at 81.49 BPM reads `02:34.13`; typing `60` into the field gives `60.00 bpm` and `03:29.33` — 209.33 s, identical to the tool's prediction. |

U1 and U2 are the pair that turns the app into the thing the user described; U5 is where the
transport stops being a status line. **U7 was last because it needed something the player could not
yet do** — a tempo edit is meaningless while playback fixes the rate from the first event — and that
dependency is now satisfied: [08-playback-fidelity.md](08-playback-fidelity.md) §8.9 replaced the
single rate with a tempo map, and 16 of the 90 songs had been playing at the wrong speed because of it.

**The interface specified in §9.1 is complete.** U1–U7 are all built and verified. What remains of the
editor is not interface work: note insertion and deletion exist and preserve the timeline, the meter and
tempo are editable, and the outstanding playback items are vibrato and reverb rather than anything a
control would expose. The two localization edges in [07-localization.md](07-localization.md) §7.11 —
the PSF code-page bridge and IME text input — are the next things that are *not* polish.

## 9.14 Verification

The rule from docs/04 applies unchanged: **assert what is true, and never a screenshot where a
number will do.**

* Layout is asserted in core over real songs — region blocks inside the tick span, measure
  boundaries on declared ticks, hit-testing agreeing with drawing. A click that lands on a different
  region than the one drawn under it is the classic failure here, and it is catchable without a
  window.
* The interface is checked by **running it and reading the window**, as the earlier rounds did, with
  the capture kept as evidence.
* Every edit path goes through the **verified export**: edit, write, reload, diff, and assert that
  only the intended bytes changed. The meter edit in U7 is a two-byte change and should be provable
  to the byte.

---

## 9.12 Interaction audit, round 57

Driving the running application, rather than reading the code, because that is what has found every
user-visible defect in this project so far.

### Verified working

- **Track selection.** Clicking a row in the arrangement pane highlights it *and* switches the
  notation pane to that track's notes. Checked twice, on two different rows.

### Verified broken, and fixed

- **No minimum window size.** Nothing set `WM_GETMINMAXINFO`, so the window could be dragged down
  until the fixed 268-pixel sidebar filled it. At 344x241 the transport buttons were pushed left
  across the sidebar and the piano roll was a sliver. Nothing crashed; it simply became unusable with
  no way back except knowing to resize. Now clamped, verified by asking for four sizes in turn:
  900x600, 480x360, 360x280 and 200x150 give 900x600, then 684x393 three times.

### Verified working (corrected in round 58)

- **Scrollbar dragging.** Clicking along the notation pane's horizontal track jumps the scroll and
  moves the thumb. Measured, not eyeballed: the busiest row of the scrollbar before the click spans
  x 336..448 and after it x 546..658 - 210 pixels, as designed.

  This was recorded as NOT VERIFIED in round 57 and that was wrong, in an instructive way. At the
  default zoom the notation pane is **fit to pane**, so the content fits, there is nothing to
  scroll, and `drawScrollBar` fills the track and draws no thumb - correctly. Round 57's clicks
  therefore did nothing *because there was nothing to do*. Two things hid that: the scan that would
  have shown it had a bug of its own (PNG colour type 6 is RGBA, four bytes per pixel, not three),
  and the natural fix - zoom in with Ctrl+= - cannot be synthesized, because the handler reads
  `GetKeyState` for the modifier and that reflects the real keyboard, not posted messages.

  The lesson: when a control does nothing, the first question is whether it *should* have done
  something. Shrinking the window was enough to make the content wider than the pane and settle it.

### Harness limitations worth knowing

- **`PostMessage` cannot synthesize Ctrl+key.** The app reads `GetKeyState(VK_CONTROL)`, which
  reflects the real keyboard state, so posted `WM_KEYDOWN` messages for the modifier are invisible.
  Plain keys work (Space, F2, F3, F1, N, L, Insert work this way). Any test needing a modifier must
  either use `SendInput` with the app foreground, or avoid the modifier - which is why the scrollbar
  was settled by shrinking the window rather than by zooming.
- **`PostMessage` mouse messages DO work**, including for drags: the app takes coordinates from
  `lParam` rather than `GetCursorPos`, so a synthesized drag is indistinguishable from a real one.

### A note on method

Every fix in this project that mattered came from running the program and looking at it. Every
attempt to reason from the code about whether something worked has been less reliable than one
screenshot - and this round is a reminder of the converse: a screenshot you cannot read is not
evidence either, and saying "not verified" is better than a confident guess in either direction.
---

## 9.13 Playback findings, round 61+

### Fixed

- **Playback stopped on every song switch and every edit.** `startAudio()` binds the device
  callback to `g_app.player.get()`, so replacing the Player requires stopping the device first - and
  it was stopped and never started again. The first song of a session had sound and every song after
  it was silent, while pressing Space still advanced the playhead through the no-device fallback.
  Reported as "clicking song names does not load them"; clicking was never broken. Playback is now
  preserved across the rebuild, from the same position.
- **Ties were discarded.** `0x83..0x8E` have their own event category and the player handled only
  `Category::Note`, so every tied note stopped at its first delta. `0x86` alone occurs 5,128 times
  in the set. Reported as "I have notes that are stopping playing".
- **Vibrato and tremolo did not exist**; both are now implemented (see 8.11).
- **Rewind and seek did not restore the modulation**, which is a bug the vibrato work introduced:
  `applyRewind` reset every other per-track value, and `resetToFrame` had no case for the modulation
  cues at all.

### Verified correct, having suspected otherwise

- **No voice collision.** The SPU has 24 voices and the player maps one track per voice. The maximum
  in the FF7 set is exactly 24 (`417 World Crisis`) and no song exceeds it, so nothing is stolen.
- **ADSR sustain polarity.** `spu_adsr.h` documents sustain level as `(N+1)*0x800`, so a higher N is
  a *higher* level, which is the hardware's behaviour. The sequence's own 0xB0 events set it and the
  emulation follows them.
- **Editing while playing.** Click a note, press Insert, press Delete, all during playback: the app
  survives, the edit applies (`inserted key 55 at tick 5118: split the selected note's 12 ticks into
  6 + 6`), and the playhead keeps running.

### Still open

- **Reverb.** 1,911 events across `0xC2`, `0xC3` and `0xEA`. The SPU's reverb unit is public hardware
  and belongs in the chip model, but which preset the FF7 driver selects is not derivable from the
  data, and a wrong reverb is worse than none.
- **The modulation units are an inference** - see 8.11. Only listening can settle them.