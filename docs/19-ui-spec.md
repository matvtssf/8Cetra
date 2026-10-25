# 19 — UI spec (the user's own words)

**Why this file exists.** This spec was dictated by the person using the app, describing what they had asked
for in an earlier session and what is wrong now. It was lost once — the migration went several rounds
without it and rebuilt panes that contradicted it. It is written down here, in their words, so that cannot
happen again.

**Status: current.** Not a plan, not a proposal — a requirements list. Where a Qt pane disagrees with this
file, the pane is wrong. **Last revised 2026-10-18;** later rounds supersede details here — flat knobs
everywhere (docs/145 §2) and the rail hiding when no song is loaded (docs/145, AGENTS.md §8).

---

## Instruments tab

### 1. The instrument field block
* Instrument **name / source / GM patch** go on the **left** side of the pane.
* On the **right** side put **Kind** and its switch (the Drum ⇄ Melodic toggle).
* Change that label from **"Kind"** to **"Type"** — *"type makes more sense"*.
* **Remove the "Assigned Samples" section** from here; it moves to the keyboard / sample-details area (item 4).

### 2. Envelope pane
* **Move it to the TOP** of the pane stack.
* There are **squares drawn around the knobs** — *"let's lose those"*.
* There **is** an ADSR label under each value. **Put the ADSR labels ABOVE the knobs** instead.
* **Reduce the size of the ADSR envelope view** on the right, and **keep open space** for options still to
  be added. The open space is a requirement, not waste.

### 3. Keyboard pane
* **Move it ABOVE the sample view.**
* **The keyboard is broken — it does not look like a keyboard.** Specifically: *"the black keys are
  extending to the bottom"*. They must not; a black key is short, occupying only the upper part of the key
  bed.
* *"I'm not sure what the green lines are."* If they are velocity, then velocity must read clearly:
  **a press deeper into the key gives a HIGHER velocity** (*"higher = lighter velocity"*).
* The keys must **show the SAMPLE NUMBER** for the sample assigned to them (see item 4).

### 4. Sample list and Sample View
* The **sample list moves out of the left column and into the Sample View** pane.
* New shape of that pane: **left column = the sample list**; the **highlighted sample is the one the
  instrument uses**. **Right column = a much smaller waveform view** than today.
* **Clicking a sample in the list selects it.** The **keyboard then shows that sample's NUMBER** on every key
  it is assigned to.
* For FF7, an instrument's sample is assigned to the **whole keyboard**: *"in FF7 I'm not sure if you can use
  multiple samples in an instrument outside of a drum. So we should just treat the sample assigned to the
  entire keyboard."* So: **one assigned sample covering all keys, with its number drawn on the keys.**
* The assignment numbers matter because they *"will be majorly important in FF8 and 9"* — keep the data path
  able to express a per-key-range assignment later, but **do not build that UI yet**. **UPDATE 2026-10-18:**
  the per-key-range UI now exists — the Instruments tab's KEY MAP section edits FF8/FF9 key-split regions and
  FF7's twelve-record drum kit, and EFFECT DESTINATIONS shows where each value lives per output driver. See
  [docs/81](81-instrument-standard.md); this item's "not yet" is historical, not current.
* The click-to-change-the-cursor idea the user floated is **not required**; the important part is the number
  display.

### 5. Sample Details
* **Remove it.** *"It's basically just a repeat of what's in the Samples tab."*

### 6. The 2026-10-18 key-map rework (this supersedes parts of items 2-4)
The user's words: *"horizontal channel strips. Volume, Pan, ADSR settings should all be knobs. Reverb should be
an on off switch ... Sample column should be first. The keyboard should be on top above the Keymap. The sample
numbers on the keyboard should be aligned to the bottom of the key ... separate the samples by colour ...
use the same sample colours ... add an envelope preview on the right side of the table ... The Effect
Destinations looks like an informational panel ... move it to a modal ... There is an envelope pane down
below, that should probably be removed."*

* **The keyboard is ABOVE the key map**, above every other pane in the detail stack. Its sample numbers are
  **bottom-aligned** on each key, drawn over a **3px band in the sequencer's own sample colour** (the piano
  roll's per-instrument palette), with a 12% colour wash on white keys. The octave label ("C4") moved to the
  key's top where the number used to be.
* **The key map is a list of horizontal CHANNEL STRIPS**, one per region/drum record, in this order:
  **SAMPLE** (a chooser, first as requested, its rows and current text in the sample's colour), LOW/HIGH KEY
  (or KEY/REL UNITY) as text fields with **stacked** up/down arrows, then VOLUME, PAN, ATTACK, SUSTAIN RATE,
  SUSTAIN MODE and RELEASE as **knobs** (the existing knob design, 40px), then **REVERB** as the mapping
  modal's on/off switch (label left, indicator right; on = checked, off = unchecked, and a melodic region's
  "inherit" = partially checked). A strip is selected by clicking it and is outlined.
* **An ADSR ENVELOPE PREVIEW sits at the right of the strips**, showing the highlighted row's real envelope
  curve; with no row highlighted it shows the resolved articulation's own envelope.
* **The bottom ENVELOPE PANE is REMOVED.** Its knobs are the strips' editable knobs; its graph is the
  preview. `EnvelopePane` remains in the codebase for any other use but is not in this tab.
* **EFFECT DESTINATIONS is a MODAL** opened by a button beside the key map's heading; it keeps the OUTPUT
  DRIVER line, the TARGET DRIVER picker, the eight-row table and the APPLICATION sentence.
* The **SAMPLE VIEW** stays at the bottom of the stack. The "keep open space" instruction in item 2 is
  satisfied by the preview column's fixed width and the layout's bottom stretch.

### 7. The second pass on the rework (2026-10-18, same day)
Follow-ups, verbatim where they name a defect:

* **The top block is a two-line header.** *"For GM let's put the full label MIDI PRG# and put it on the same
  line as 'Name', and for GM NOTE we can put just 'NOTE' and put it on the same line as 'Source' just to
  clean things up a bit up top.. and maybe make it look like a header."* Row 1 is `NAME` + `MIDI PRG#`,
  row 2 is `SOURCE` + `NOTE`; a 1px rule under the block separates it from the keyboard.
* **Knobs have no body fill.** *"I'd also prefer not to have background colours for the knobs please — or at
  least make it the same colour as the row."* On the strips the raised disc is off, so the strip's own
  background (including its selected tint) shows through; the envelope pane and the arrangement keep theirs.
* **More contrast.** *"give the buttons and text borders more contrast."* Buttons, text fields, the sample
  chooser, the reverb switch and the painted step buttons use the Theme's strong border.
* **The step buttons are the widget's own.** *"The up and down buttons don't look right either."* After a
  stylesheet attempt, both the strips' key fields and the header's two fields are `ValueSpin` (ui/value_spin.h):
  a line edit whose stacked up/down triangles are painted in the Theme, with typing, wheel, arrow keys and
  range checks; "no value" shows the em dash.
* **The strip column ends after REVERB and the envelope grows.** *"The sample strips look too wide, we can
  probably cut that pane's length to stop right after the reverb, and then make the envelope larger, then of
  course below it we'll find more info we can put in that blank spot."* The column is sized to its controls;
  the envelope preview takes the remaining width, grows to 300px tall, and the space below its caption is
  left empty for that further information.
* **Header captions are centred.** *"The header labels should probably be centered too please."*
* **TYPE is ONE switch, not two checkboxes.** *"should it be switches for Melodic/Drum independently or
  should it just switch between melodic and drum?"* It is one exclusive two-state switch: the model has one
  `kind`, a `QButtonGroup` makes the halves mutually exclusive, and clicking the selected half cannot unset
  it. The two labels are the two values the field can hold.


---

## MML tab

The view is *"looking good so far"*, with two refinements.

### 1. Edit mode must not look like a different program
* Clicking **Edit** currently changes the entire layout into something that reads like a text file. It should
  **keep the view exactly the same**, and instead put a **red outline around the whole pane** to signify that
  you can edit things.
* If an edit **does not parse**, the pane's **outline should flash**, and a **status message at the bottom**
  should state **"invalid MML"**.

### 2. Clicking the MML should drive the song
* In **non-edit mode**, clicking **any part of the MML** should make the music **jump to that point in the
  song**.
* The **`#track` headers** behave like channels:
  * **left-click** → **mute / unmute** that track;
  * **middle-click** → **solo** that track;
  * **right-click** → **all tracks back to unmuted**.

---

## General rules the user has stated, outside this spec

* **No emoji in the product.** (The transport buttons were Unicode media glyphs; they are words now.)
* **Pausing and stopping must let the reverb ring out.** *"when you pause or stop I am not hearing the reverb
  ring out. Instead everything goes instantly silent. Then when unpausing I can hear the rest of the ring
  out."* And the framing that settles the design: *"We're not building an SPU emulator here, we're building a
  true sequencer that just kinda sounds like the real thing, which means we're not limited to hardware
  limitations."*
* **An instrument's own release must ring out too**, not only the reverb.
* **Import/export belong in the File menu**, not as status-bar buttons.
* **There should be no Windows title bar.** File / Edit menus, plus a **View** menu; the rest of the top bar
  is a **drag area to move the window**.
* **The song file list belongs in the Songs tab**, not as a column that is always visible on the left.
* The app **must stay portable to other operating systems**.
* The toolkit choice was constrained to something **free for open-source apps**.
