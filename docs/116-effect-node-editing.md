# 116 — Effect-tab nodes: move, delete, edit; the explanation pane becomes a field editor

**Status:** implemented and verified 2026-10-20 (fourth effect-lane round. The user's message was six numbered
points; point 3 — adding nodes — was explicitly deferred: *"we need to be able to add some but that is far more
complicated. I'm thinking an add button but hold off on this we need to brainstorm a design."* It is NOT
implemented here, and §3 records the options for that brainstorm.)

The user's words, condensed (the full message is quoted in the round's commit):
1. all effect tab nodes need to be **moveable in the time line**;
2. **deletable with a right-click**; start and end (landing) nodes of a ramp are one pair — both highlight when
   either is clicked, and deleting either deletes both;
3. **add** nodes: hold off (see §3);
4. **lose the top edge of the effect pane's node details** ("I don't want to have numbers up there, it's
   ugly"), and replace the left "explanation" pane with **drop-downs and labelled text fields**, one per node
   parameter, editable;
5. **Main tab = a summary of all tabs in use**, and the tempo lane is **not** a permanently pinned band — it
   becomes the **top row** of the rows;
6. **a header bar for the effect pane**, blank for now, to be filled later.

---

## 1. Moving a node (item 1) and deleting one (item 2)

### 1.1 Why a move is a reorder, not a tick assignment

AKAO is a delta stream: the clock advances only at note/tie/rest bytes, so a control event's tick is a
**note-boundary tick**. "Move this node later" therefore cannot be a free tick assignment: the event has to be
reordered to another boundary, or rests would have to be invented (which would change the timeline the user did
not ask to change). The core primitive is `akseq::edit::moveControlEventToTick()` in
`core/include/akseq/edit/song_edit.h` / `core/src/edit/song_edit.cpp`:

* it **snaps** to the nearest legal boundary (tick 0, the start of any timed event, the track's last tick); a tie
  goes to the earlier boundary, so a drag between two notes moves less rather than more;
* it reorders the event in the track's event list (before the first timed event on the snapped tick, after any
  same-tick controls), and leaves **every other event's tick untouched**;
* the event's byte count does not change, so no offset shifts are produced. It refuses a non-control event
  (a note's gesture is `moveNoteStart`).

The rack commits a drag only on mouse **release** (a dashed ghost line shows the landing tick while the button is
down), so an abandoned drag changes nothing.

### 1.2 Delete is a length-changing edit, and it says what it refuses

`akseq::edit::deleteControlEvent()` removes the event and shifts every later byte down by the event's width — the
same bookkeeping every other length-changing edit does: later event offsets, branch destinations and loop points
move with it, and the `Shift` list travels into the undo record so a later export's preserved source bytes follow
the model. It **refuses** when a branch targets the bytes being removed, rather than silently retargeting a jump
(the same rule `deleteNote` already had).

A combined Volume lane point owns a 0xA3 and a 0xA8 on the same tick: the view sends both offsets and the shell
deletes them in **descending offset order**, so deleting the first cannot move the second out from under the
second request.

### 1.3 The pair rule

A ramp's start and landing glyphs are **one event** (they share the source offset; the start owns the length, the
landing owns the target). Selection is therefore paired: `levelNodeSelected()` / `effectNodeSelected()` ring every
glyph whose offset equals the selected one, so clicking either handle highlights both. Deleting either one sends
that one event's offset — which removes both glyphs, exactly the user's "deleting one node or the other deletes
both". The field editor distinguishes the handles by suffixing " (landing)" and edits the landing's numbers
(target; length when dragged) through the same event.

### 1.4 Undo and the shell path

Every gesture goes through one request (`akseq::ui::RackNodeEdit`, three actions: Move, Delete, SetOperand) and
one shell entry point, `MainWindow::applyRackNodeEdit()`. The shell resolves the request's source offsets against
the **model** sequence (the pages are built from the loop-expanded view), applies the core primitive, and commits
through a new `applyModelChange(label, shifts)` overload so the Player rebuild, view refresh and undo happen
exactly as for every other edit. A move that snaps back to its own tick returns success with **no undo entry**.
`EffectRackView::setTabs` now no-ops when the in-use tab list is unchanged, because `refreshEffectRack()` calls it
after every edit and rebuilding the pages there would destroy the page whose node was just edited (the selection
would jump to the first node on every drag).

---

## 2. The explanation pane became a field editor (item 4)

The per-effect page used to have a **value strip along its top edge** ("8 nodes: ADSR attack rate x1, …") and a
left pane that explained the selected node (kind, values, law badge, citation, export sentence). The user asked for
both to go: the numbers strip is **removed**, and the left pane is now a real form — labels on the left, a text
field or drop-down on the right, one row per parameter the selected node actually carries.

* Fields are built from the selected node's kind, and for a ramp's landing from its role: TICK / VALUE / TARGET /
  LENGTH / DELAY / RATE / FORM / DEPTH / RANGE / SPEED / MODE / DECAY / SUSTAIN (locale keys `effect.edit.*`,
  en and ja). A drop-down is used where the value is an enumeration: LFO form (0..15), vibrato depth range
  (narrow/wide), ADSR mode selector (0/1/3/5/7).
* Numeric fields are `QLineEdit`s with the field's own range enforced by a validator plus a clamp on commit; a
  drop-down commits on selection. Every commit goes through the same `RackNodeEdit` a drag does — the view maps
  the field to its **operand byte** and mask (e.g. 0xAA pan masks 0x7F; 0xB8 arm splits delay/rate/form across
  three operands; 0xBD packs the vibrato depth and range bit into one byte; 0xB0 packs decay and sustain in two
  nibbles of two bytes; a pitch-slide landing's target is written as the s8 **delta** from the start value).
* Read-only nodes (the derived default level, a fade cut, a note-on reset) show their kind and no fields.
* No explanation text is drawn anywhere on the page: the law/export/opcode sentences are gone with the pane.
* Because a commit rebuilds the page inside the field widget's own signal, the editor is repopulated on a
  zero-delay timer (`suppressEditorRefresh_`), so the widget that emitted the signal is not deleted mid-slot; a
  refused edit re-reads the editor from the model so the field shows the value actually in force.
* `pageEffectNodeReport` / `pageLevelNodeReport` now report `editorFields` (how many controls the editor built)
  instead of a rendered-text length; `--selftest-ui` checks that count, that a typed field reaches the event and
  re-reads from the rebuilt node, and that move/delete are each one undoable edit.

---

## 3. Item 3 — adding nodes: NOT implemented, design options recorded

Held off at the user's instruction ("hold off on this we need to brainstorm a design"). What exists to build on,
and the three shapes worth discussing, recorded so the next round starts from the primitives rather than from
scratch:

1. **Add button in the (new, blank) header bar + placement click.** The button arms a "place a node" mode; the
   next click on the lane chooses a tick (snapped to a boundary, §1.1) and inserts the effect's default event with
   `insertControlEventBytes()`. Simple, discoverable, but an extra mode.
2. **Right-click menu on the lane: "Add node here".** No mode; the click position supplies the tick. Needs a
   per-effect default event table (what operands a new Pan set / Pan LFO arm / ADSR command carries), which is a
   musical default decision, not an opcode one.
3. **Drag out of an existing node** (duplicate-and-offset) — the least typing and the most natural for a ramp
   chain, but the most state.

Shared prerequisites, all already true after this round: the core insert primitive exists and maintains shifts
(`insertControlEventBytes`), the shell edit handler and undo path exist, and the editor can edit whatever is
inserted. The missing decision is the **default values** and the interaction; the header bar (item 6) is the
natural home for an Add affordance.

---

## 4. Main tab: a summary of the in-use tabs, with Tempo as the top row (item 5)

The Main page no longer paints a tempo band pinned to its bottom, and `rebuild()` no longer just hands over
whatever `effectLanes()` returned. It builds **one row per in-use EffectKind** in tab order — including a tab whose
effect was only switched and has no breakpoints (a missing row and an empty lane are different statements) — and
the **tempo map is drawn as the first row** of that stack, above the effect rows. The page is still not a scroll
area: with more rows than fit, the lower ones are clipped, as before.

Readback in `--selftest-ui` (Corridors track 6):
`effect rack main summary: rows=5 insertedTabs=4 tempoTop=1 labels='Tempo,Volume,Pan,Echo,ADSR' … PASS`.
(The volume page's row also says "3 pts", etc., because every row keeps its point count in the left column.)

## 5. The header bar (item 6)

`EffectRackView` now has a 20-pixel header strip above the pages (`headerBar()`, item 6 of the round). It is
**blank on purpose** — the user asked for the bar now and for its options later. It is a real widget (not a paint
offset), themed from the `Theme` (window tone + one-pixel bottom seam, no colour literals in the view).

---

## 6. Verification

| item | result |
|---|---|
| Build (`build-tabs`, Release/Ninja, Qt 6.12.0, FF7PSF fixture) | full tree builds; `ui/` is `/W4 /WX`, zero warnings |
| `ctest --test-dir build-tabs` | **139/139 passed** (the suite grew by the new `effect_edit` test) |
| `tests/effect_edit` (new) | **38/38** — move snapping (nearest boundary, tie to earlier, end tick), reorder leaves every other tick, refusals (note/missing offset/track); delete shifts later offsets/branch destinations/loop points and reports the `Shift`, refuses a branch into the removed bytes; two-offset delete in descending order; operand set keeps the decoder's convenience fields, refuses a bad index/value |
| Existing suites | `volume_lane` **165/165**, `effect_nodes` **164/164**, `loc_catalog` green after its expected-key list met the new keys |
| `--selftest-ui` (Corridors t6, canonical handler) | exit 0, PASS; the round's lines: `main summary … PASS`, `header present=1 height=20 empty=1 … PASS`, node edit/move/field/delete each PASS with "one undoable edit"/"removes the node through the same request" |
| Screenshots looked at (`build-tabs` binary) | Main: blank header bar, Tempo as the first row (112-112) then Volume/Pan/Echo/ADSR rows with point counts; Pan page: no numbers strip, left form "Pan set / TICK 0 / VALUE 64", LFO scope and nodes unchanged; Volume page: "Expression set / TICK 0 / VALUE 80" |
| Locales | `locgen: 1554 keys, en and ja complete` (the new `effect.edit.*`, `undo.label.rack*` and `status.nodeedit.refused` keys included) |

Known limits, stated:

* **Adding nodes is not implemented** (item 3, deferred at the user's request — §3).
* A moved node snaps to a **note boundary**; it cannot land mid-note without changing the timeline, which this
  round deliberately does not do.
* Edits resolve against the **model** by source offset. For a node drawn inside a counted loop's repeated passes,
  the displayed copy maps back to the one source event, so editing a repeated pass edits the source event (and all
  its passes). This is the same rule the edit primitives already had; there is no per-pass model.
* The pair highlight is by shared source offset, which is how a ramp's two glyphs are modelled; two independent
  events that happen to share a tick are not a pair and are not highlighted together.
* An edit that changes an effect's `inUse` set (e.g. deleting the last event of an inserted effect) rebuilds the
  tab list, so the selection lands on the first node of the new page rather than the old one.


---

## 7. Additions after the first pass (same round, user follow-ups)

The six items above were reviewed by the user, and the review added a further list. None of it changed the
model rules in section 1: every new control goes through the same RackNodeEdit request, the same core operand
write and the same undo path.

### 7.1 The LFO FORM is a button with a modal of rendered shapes

The user: "for the LFO dropdown, let's make it a button and a small modal of realtime-rendered modulators in a
list can display with their index numbers in their corner." Implemented in ui/lfo_picker.h/.cpp:

* the editor's FORM row is a LfoShapeButton - a miniature of the current form with its index in the corner;
* pressing it opens a small modal of all **16** forms, four per row, each drawn by sampling the driver's own
  akseq::play::lfoForm table (the same table the Player steps through - the picture is the shape the audio
  plays, not an icon), with the form's **index in the cell's corner** and the current form ringed;
* a form this build does not carry is drawn as a dashed flat line, never as an invented sine;
* the button, the modal's cells and the check render share one painter, so they cannot disagree;
* --selftest-ui: "effect rack lfo picker: tab=4 form=9 report='formPicker=1 entries=16' ... PASS" and
  "effect rack lfo picker field: form 9 -> 10 readBack=10 undoDepth=1 ... PASS" (the modal's choice is the same
  field-commit path). The rendered grid was written to a PNG with the same paint code and looked at:
  sixteen cells, square/ramp/sine/staircase/random shapes, indices 0-15 in the corners.

### 7.2 The fade/slide editor answers "Tick and Length is not enough information"

The user's questions and the answers the editor now gives:

| user's question | answer |
|---|---|
| "it says Expression Fade but it's a fade out right?" | The title is the node's name; the **direction** is a derived fact of FROM and TO, so it is now a labelled field. |
| "how does a user change the type?" | The **DIRECTION drop-down** (fade down / flat / fade up). A direction is not an independent operand: choosing one writes the TARGET that implies it, keeping the current span (a flat ramp gets a sensible default span - 64 for level fades, 12 for pitch). |
| "what determines the speed of the fade?" | The **LENGTH** in ticks together with the distance FROM->TO. Both are fields now, and a read-only **RATE / 100t** shows the resulting slope (e.g. 26 for 16->41 over 96 ticks). |
| "where does it fade to?" | **TO** (the event's target operand), editable on the START as well as on the landing - either handle edits the same event. |
| "shouldn't the polygon connecting the start and end highlight?" | Yes: with a ramp selected, the **segment between its two glyphs and both ends are drawn in the accent colour** (seen in the looked-at screenshot). |
| "can I not independently move each handle where the length can change?" | The **start** carries the event's tick; moving it moves the whole fade and the landing follows at start+length. The **landing's TICK** is now an editable field (endTick) that writes the new LENGTH, exactly as dragging the landing does. |
| "if I move a node, shouldn't it recalculate the ticks/lengths of nodes around them?" | Breakpoints own no time: the segments between them are **derived**, so they redraw automatically. For a fade pair the derived numbers are explicit: moving the start moves the landing tick, moving the landing changes the length, and the drag shows the value it will write (a "TICK n" or "LEN n" readout next to the ghost line). |

The ramp editor is now: TICK (start) / FROM (read-only: the level in force, not an operand) / TO / LENGTH /
DIRECTION / RATE per 100 ticks; the landing shows its tick (read-only label, editable value = length), FROM, TO,
LENGTH, DIRECTION, RATE. Selection restore after an edit now remembers **which handle** was selected, not only
the event, so dragging a landing leaves the landing selected (before this fix the selection jumped to the start
and the pane looked stale).

### 7.3 The CROSSFADE (overlay) tab is typed and editable

The user: "none of the crossfade nodes have any editable information, I can't move their nodes ... nor can I
select the sample the repeated notes in the hardware channels are supposed to play." The Crossfade lane had only
a synthesised balance curve; now extractCrossfade produces typed nodes for its four commands:

* 0xF4 OverlayVoiceOn -> **CrossfadeArm**, carrying **TWO program numbers**: the primary voice's articulation
  and the overlay voice's. These are the samples the repeated notes play.
* 0xF5 OverlayVoiceOff -> **CrossfadeOff**.
* 0xF6 OverlayVoiceBalance -> **CrossfadeBalance** (0..127).
* 0xF7 OverlayVoiceBalanceFade -> **CrossfadeBalanceFade**, a start/landing pair exactly like every other ramp
  (start owns the length, landing owns the target; an interrupting balance event cuts the landing).

The editor exposes the arm's two programs as **combo boxes over the loaded bank's program names** (e.g.
"84: stringsF", "83: stringsN"), so the user picks a sample by name; moving/deleting/undo go through the shipping
handler unchanged. The overlay layer is native to the PlayStation target and is DROPPED by name for the SNES
targets (no writer in this build expresses a second chip voice) - checked in tests/effect_nodes. Screenshot
looked at: Crossfade page, arm selected, PRIMARY PROGRAM 84: stringsF, OVERLAY PROGRAM 83: stringsN.

### 7.4 ON/OFF effects: selectable, movable, deletable - with a diagram and one sentence

The user: "Sample offset probably doesn't need any information in the left pane but I should still be able to
select and delete their nodes ... same with all other on/off effects right?" - and then asked for "a preview
picture of how it works" and "a brief explanation of what the effect does". Both are done:

* every switch page's lane points (Slur, Legato, SampleOffset, Sustaining, PitchMod, Noise, ReverbDepth) are now
  **selectable, draggable and right-click deletable** through the same request the typed nodes use;
* the left pane of a switch page is a SwitchInfoPanel: the effect's name, the selected command's tick and state
  (ON/OFF), **a schematic of the mechanism**, and **one sentence** about what the command does
  (effect.switch.<kind>.name/.explain, en+ja). The schematics: Slur = two notes tied by an arc; Legato = two
  notes joined by a beam; SampleOffset = a waveform whose pre-loop part is dashed and chopped by the loop line;
  Sustaining = a held bar with a release marker; PitchMod = carrier and modulator waves; Noise = a jagged
  waveform; ReverbDepth = a direct hit followed by decaying reflections;
* **PMOD also names the pair**: the current channel is the carrier, the previous channel is its modulator, and
  each is shown with the loaded bank's sample name - the user's example: "if track 2 is being modulated, then
  you would put Track 1 as the modulator and put the sample name in it too." Verified on Voice of Lavos
  (CTSNES) track 2: "effect rack pmod pairing: tab=10 report='kind=pitchMod selection=1 carrierTrack=2
  carrierSample='trombone' modulatorTrack=1 modulatorSample='resonantnoise'' ... PASS", and the looked-at panel
  shows "Carrier: Track 2 - trombone" / "Modulator: Track 1 - resonantnoise" beside the two-wave schematic.
  (The pairing is the hardware's 1:1 track->voice relation; the modulator is the sequencer's previous channel.)

### 7.5 The ADSR page's left pane is a five-knob envelope bank

The user: "the ADSR tab is far too basic, it should have knobs in the left pane that allow the user to modify
ADSR settings." Selecting any ADSR command now shows **Attack rate / Decay rate / Sustain level / Sustain rate /
Release rate** as the project's own Knob control (the same 270-degree knob the envelope editor and the pan pots
use), with the values **latched from the last command of each field at or before the selected node** - selecting
a point shows the envelope in force there. Turning a knob writes that field's own command (0xB0's two nibbles are
separate operands), undoably, through the same request a typed field uses. Verified: "effect rack adsr knobs:
tab=6 editor='tick=0;adsrAttack=0;adsrDecay=8;adsrSustainLevel=15;adsrSustainRate=127;adsrRelease=6' ... PASS"
and "effect rack adsr knob write: attack 0 -> 1 readBack=1 undoDepth=1 ... PASS".

### 7.6 A deferred-delete painting fix found by looking

The editor rebuilds its rows whenever the page is rebuilt. deleteLater() alone left the OLD rows painting until
the event loop ran, so a synchronous rebuild showed them overlapping the new rows - visible in the first grabbed
screenshot of the ADSR knob bank. The rows are now **hidden immediately and deleted deferred**
(NodeEditorPanel::clear), which is safe inside a widget's own signal; the re-taken screenshot is clean.

### 7.7 Verification added by this pass

| check | result |
|---|---|
| full ctest (after the additions) | **139/139** in build-tabs; effect_nodes grew by the crossfade extraction case (registry 31 rows) |
| --selftest-ui (shipping handler) | **PASS, exit 0** on Corridors t7, Anxious Heart (FF7) t2, The Prelude (FF7) t1, Voice of Lavos (CTSNES) t2 |
| LFO picker | grid PNG rendered by the modal's own painter and looked at; 16 cells with corner indices; button/modal/commit path PASS |
| ramp editor + pair highlight | screenshot looked at: Expression fade, TICK 3072, FROM 16, TO 41, LENGTH 96, fade up, RATE 26; accent segment joining the pair's two rings |
| crossfade editor | screenshot looked at: arm selected, two program combos named from the bank; program write/undo PASS |
| switch pages | select/delete/undo asserted on the MODEL event count (130 -> 129 -> 130); Echo, Reverb and Slur pages exercised; panel screenshots looked at |
| PMOD pairing | carrierTrack=2 carrierSample='trombone' modulatorTrack=1 modulatorSample='resonantnoise' PASS on Voice of Lavos |
| ADSR knobs | five-knob bank readback + knob write/undo PASS; screenshot looked at |
| locales | en and ja complete for every new key (loc_catalog green) |


### 7.8 The Pitch Wheel tab's fills now meet its nodes (2026-10-21)

The user: "fix the pitch wheel fills not connecting with their nodes." Two independent readings of the same
song were producing the filled curve and the glyphs, and they disagreed in two ways:

* **the fill interpolated across HOLD segments.** A slide that lands before the next note holds its target until
  the note clears it. The envelope line draws that as a horizontal line then a step, but the fill polygon ran a
  straight diagonal from the held level to the NEXT point's level - so the fill's top edge left the line and the
  glyph it ends on. The fill now mirrors the segment: a trapezoid only for a `fadeStart` segment, a RECTANGLE
  under the held line for a hold (plus a one-pixel sliver at the step so the filled area has no gap);
* **the lane kept a cancelled slide's destination.** `extractPitch` cuts an in-flight slide at the note-on that
  clears it (a read-only CUT glyph) and never draws the destination; `effectLanes` did not cut, so its point list
  stayed non-monotonic (the future landing was appended before the reset point at the note's earlier tick), the
  fill ran past the reset and skipped backwards segments, and no cut point existed for the CUT glyph to sit on.
  The Pitch Wheel lane now carries the same `InFlightFade` state the pan lane has: a note-on (or a new `0xA4`)
  cuts the landing at the interrupting tick with the interpolated value, and the reset point is appended after it.

Verified:

* `tests/pitch_slide_semantics` grew a fixture-free section: a slide interrupted 6 ticks into a 12-tick `0 -> +7`
  becomes a CUT at the note's tick with value 4, the cancelled destination at tick 18 is gone, points are in
  time order, the landed slide holds at +5 until the clearing note, and **every Pitch Slide/Reset glyph sits on
  a lane point with the same tick and value**. The suite now reports 19 checks, 0 failures, the new section included.
* Screenshots of the Pitch Wheel page on Fabul (FF4SNES, 15 pitch nodes) before/after, cropped and looked at:
  the fill under a hold was a triangle tapering away from the line before, and is now a rectangle flush with the
  line and its end glyphs.
* Full `build-tabs` ctest 139/139 after the change.

Also found by the same pass: the Fabul selftest failed the ADSR knob check because that track has no attack
command at all, so the attack knob had nothing to write. A knob whose field has no command at or before the
selected node is now **disabled** (it still shows the value in force) rather than silently refusing, and the
selftest writes the first field that actually has a command (`adsrSustainRate` on Fabul, `adsrAttack` on
Corridors). Fabul's `--selftest-ui` is PASS exit 0 again.
